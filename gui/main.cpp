// scribbler: emulated Creality printers. A manager window with the printers, and for each
// running printer a window of its own with its screen and what one can do to the machine.
// Everything that knows about printers is in the Rust library (host/core) behind host/ffi.
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "widgets.h"
#include "view3d.h"
#include "camera.h"
#include "terminal.h"
#include "files.h"
#include "klipperlog.h"
#include "tweaks.h"
#include "u1hands.h"
#include "handpad.h"
#include "lookclosely.h"
#include "usb.h"
#include "attach.h"
#include "appearance.h"
#include "hardware.h"
#include "filament.h"
#include "sound.h"
#include "shell.h"
#include "overview.h"
#include "settings.h"
#include "graphs.h"
#include "vibration.h"
#include "plastic.h"
#include "capture.h"
#include "bedpanel.h"
#include "chips.h"
#include "klipperrestart.h"
#include "quit.h"
#include "crashbanner.h"
#include "faults.h"
#include "notify.h"
#include "flashnote.h"
#include "report.h"
#include "wizard.h"
#include "genericprinter.h"

// SCRIBBLER_CRASH_FIXTURE=FILE.json, for the self-test's pictures: a crash record (FORMAT.md's RECORD), or an object with
// "chip_crash" and/or "klipper_stop", laid over every running or not running printer's status and list entry
static QJsonObject crashFixture()
{
    static const QJsonObject f = [] {
        QFile file(envValue("CRASH_FIXTURE"));
        if (!envSet("CRASH_FIXTURE") || !file.open(QIODevice::ReadOnly))
            return QJsonObject();
        QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
        if (o.contains("chips") && o["chips"].isObject()) {      // (a run's chip-crash.json: its current records, earliest first)
            QList<QJsonObject> now;
            for (const QJsonValue &v : o["chips"].toObject())
                if (v.toObject()["over"].isNull())
                    now << v.toObject();
            std::sort(now.begin(), now.end(), [](const QJsonObject &a, const QJsonObject &b) { return a["since"].toDouble() < b["since"].toDouble(); });
            QJsonArray all;
            for (const QJsonObject &r : std::as_const(now))
                all.append(r);
            if (!all.isEmpty()) {
                o["chip_crash"] = all.first();
                o["chip_crashes"] = all;
            }
            return o;
        }
        return o.contains("chip") ? QJsonObject{{"chip_crash", o}} : o;
    }();
    return f;
}
// a status (nvm_status_json) with the fixture laid over it: it runs, and has the fixture's crash or Klipper stop
static QJsonObject withFixture(QJsonObject s)
{
    const QJsonObject f = crashFixture();
    if (f.isEmpty())
        return s;
    s["running"] = true;
    for (const QString &k : {QStringLiteral("chip_crash"), QStringLiteral("chip_crashes"), QStringLiteral("klipper_stop")})
        if (f.contains(k))
            s[k] = f[k];
    s.remove(QStringLiteral("chip_alert"));     // (the fixture's crash alerts: shell::crashAlert)
    return s;
}

static QString human(double bytes)
{
    return bytes >= 1e9 ? QStringLiteral("%1 GB").arg(bytes / 1e9, 0, 'f', 1) : QStringLiteral("%1 MB").arg(bytes / 1e6, 0, 'f', 0);
}

static QString when(double unixSeconds)
{
    return unixSeconds > 0 ? QLocale().toString(QDateTime::fromSecsSinceEpoch(qint64(unixSeconds)), QLocale::ShortFormat) : QString();
}

static void complain(QWidget *parent, const QJsonObject &r)
{
    if (!r["ok"].toBool())
        QMessageBox::warning(parent, QObject::tr("scribbler"), r["error"].toString(QObject::tr("Something went wrong.")));
}

static QString networkName(const QString &key)
{
    if (key == "ethernet")
        return QObject::tr("Ethernet");
    if (key == "wifi")
        return QObject::tr("Wi-Fi");
    if (key == "both")
        return QObject::tr("Ethernet and Wi-Fi");
    return QObject::tr("None");
}

// A question before something that cannot be undone: the button that does it is named after what
// it does, and Cancel is the default (Enter and Escape both leave things as they are).
// The button that does the damage takes no key until the user has moved to it (Tab, an arrow key).
// Qt hands the keyboard to a box's first button as it comes up (and says "Tab" as the reason), and
// KDE lets Enter press whichever button has the keyboard: Enter would do the damage.
class KeepOffButton : public QObject
{
public:
    KeepOffButton(QAbstractButton *danger, QAbstractButton *safe) : QObject(danger), danger(danger), safe(safe)
    {
        danger->installEventFilter(this);
        safe->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(e)->key();
            if (key == Qt::Key_Tab || key == Qt::Key_Backtab || key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Up || key == Qt::Key_Down) {
                moved = true;
            } else if (o == danger && !moved && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space || key == Qt::Key_Select)) {
                if (key != Qt::Key_Space)
                    safe->click();
                return true;
            }
        } else if (e->type() == QEvent::FocusIn && o == danger && !moved) {
            QTimer::singleShot(0, safe, [s = safe] { s->setFocus(Qt::OtherFocusReason); });
        }
        return false;
    }

private:
    QAbstractButton *danger, *safe;
    bool moved = false;
};

static bool sure(QWidget *parent, const QString &title, const QString &text, const QString &more, const QString &verb)
{
    QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Cancel, parent);
    box.setInformativeText(more);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // (Qt's own box, not the desktop's: KDE's takes the buttons but not which one is the default,
    // and gives the keyboard to the first - Enter then did the damage. Seen: Delete, Enter removed
    // a printer.)
    box.setOption(QMessageBox::Option::DontUseNativeDialog);
#endif
    auto *yes = box.addButton(verb, QMessageBox::DestructiveRole);
    yes->setAutoDefault(false);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setEscapeButton(QMessageBox::Cancel);
    box.button(QMessageBox::Cancel)->setFocus();
    new KeepOffButton(yes, box.button(QMessageBox::Cancel));
    box.exec();
    return box.clickedButton() == yes;
}

// Before a running printer is switched off (or off and on again): asked only where a print would
// be lost. `job` is the job's state as the printer's network says it ("printing", "paused", "idle"
// ...), empty where nothing answers there: then it cannot be told, and that is said.
static bool sureToCut(QWidget *parent, const QString &title, const QString &name, const QString &job, bool restart)
{
    if (job == "printing" || job == "paused")
        return sure(parent, title, restart ? QObject::tr("Restart \"%1\" while it prints?").arg(name) : QObject::tr("Power off \"%1\" while it prints?").arg(name),
                    QObject::tr("The print in progress will be lost, as when you pull a real printer's plug."),
                    restart ? QObject::tr("Restart, lose the print") : QObject::tr("Power off, lose the print"));
    if (!job.isEmpty())
        return true;        // nothing is printing
    return sure(parent, title, restart ? QObject::tr("Restart \"%1\"?").arg(name) : QObject::tr("Power off \"%1\"?").arg(name),
                QObject::tr("Can't tell whether it is printing: there is no answer on its network. A print in progress would be lost, as when you pull a real printer's plug."),
                restart ? QObject::tr("Restart") : QObject::tr("Power off"));
}

// (after sure(): it asks before stopping)
#include "shaperab.h"

// ---------------------------------------------------------------------------------------------
// A running printer's window

class PrinterWindow : public QMainWindow
{
public:
    // embedded: not a window of its own but the manager's Screen tab - the screen, what can be
    // done at the printer and the logs, in one fixed arrangement, without the menus and rows
    PrinterWindow(const QString &id, std::function<void()> changed, bool embedded = false) : id(id), changed(std::move(changed)), embedded(embedded)
    {
        if (embedded)
            setWindowFlags(Qt::Widget);
        setAttribute(Qt::WA_DeleteOnClose, false);
        // Everything in the window is a panel that can be dragged by its title to another place,
        // pulled out as a window of its own, closed and brought back (View > Views, or a right
        // click on a group of tabs or a panel's title):
        // the pages in the middle as tabs of one group, the others around them. There is no
        // fixed middle; boundaries between panels are dragged.
        setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks | QMainWindow::AllowTabbedDocks | QMainWindow::GroupedDragging);
        setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);
        const shell::Look look = shell::look();
        setStyleSheet(shell::tabSheet(look, QStringLiteral("QMainWindow > QTabBar")));
        screen = new ScreenView(id);
        screen->setZoom(zoom);
        auto *holder = new QWidget;
        auto *hl = new QGridLayout(holder);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->addWidget(screen);
        screenGrid = hl;        // (a knob comes under the screen where the printer has one: showKnob)
        // the middle of the window: the screen, and a terminal on each of the board's serial ports
        screenPage = holder;
        auto *screenArea = new QScrollArea;     // (at a fixed scale the picture can be larger than its pane)
        screenArea->setWidgetResizable(true);
        screenArea->setFrameShape(QFrame::NoFrame);
        screenArea->setWidget(holder);
        addPage("screen", tr("Screen"), screenArea, tr("The printer's touch screen"));
        addTerminals();
        screen->onResize = [this] { fitToScreen(); };

        // -- actions
        auto *machine = menuBar()->addMenu(tr("&Machine"));
        // (the window can be open while the printer is off - for what is done "for its next start": then it starts from here)
        startAct = machine->addAction(themed("media-playback-start", QStyle::SP_MediaPlay), tr("&Start"));
        connect(startAct, &QAction::triggered, this, [this] {
            if (running || startBusy)
                return;
            startBusy = true;
            startAct->setEnabled(false);
            QByteArray i = this->id.toUtf8();
            statusBar()->showMessage(tr("Starting…"));
            auto done = this->changed;
            async(this, [i] { return take(nvm_start_json(i.constData())); }, [this, done](const QJsonObject &r) {
                startBusy = false;
                startAct->setEnabled(true);
                statusBar()->clearMessage();
                complain(this, r);
                if (done)
                    done();
                poll();
                if (r["ok"].toBool() && !r["note"].toString().isEmpty())
                    QMessageBox::information(this, tr("scribbler"), r["note"].toString());
            });
        });
        pauseAct = machine->addAction(themed("media-playback-pause", QStyle::SP_MediaPause), tr("&Pause"));
        pauseAct->setCheckable(true);
        pauseAct->setShortcut(QKeySequence(tr("Ctrl+P")));
        connect(pauseAct, &QAction::triggered, this, [this](bool on) {
            QByteArray i = this->id.toUtf8();
            async(this, [i, on] { return take(nvm_pause_json(i.constData(), on)); }, [this](const QJsonObject &r) { complain(this, r); poll(); });
        });
        auto *restart = machine->addAction(themed("view-refresh", QStyle::SP_BrowserReload), tr("&Restart"));
        restartAct = restart;
        connect(restart, &QAction::triggered, this, [this] {
            if (running && !sureToCut(this, windowTitle(), title, jobState, true))
                return;
            QByteArray i = this->id.toUtf8();
            statusBar()->showMessage(tr("Restarting…"));
            async(this, [i] { take(nvm_stop_json(i.constData())); return take(nvm_start_json(i.constData())); },
                  [this](const QJsonObject &r) { statusBar()->clearMessage(); complain(this, r); poll(); });
        });
        // FIRMWARE_RESTART: Klipper again, with the chips it lost (klipperrestart.h); not the printer's power
        restartKlipperAct = machine->addAction(klipperrestart::label().replace("Klipper", "&Klipper"));      // (no icon: not the printer's Restart)
        restartKlipperAct->setToolTip(klipperrestart::tip());
        restartKlipperAct->setStatusTip(klipperrestart::tip());
        connect(restartKlipperAct, &QAction::triggered, this, [this] { restartKlipper(); });
        auto *off = machine->addAction(themed("system-shutdown", QStyle::SP_MediaStop), tr("Power &off"));
        offAct = off;
        connect(off, &QAction::triggered, this, [this] { powerOff(true); });
        connect(machine->addAction(themed("preferences-system", QStyle::SP_FileDialogDetailedView), tr("Se&ttings…")), &QAction::triggered, this, [this] { if (openSettings) openSettings(); });
        connect(machine->addAction(tr("&Logic analyzer")), &QAction::triggered, this, [this] {     // (capture.h)
            capDock->show();
            capDock->raise();
        });
        machine->addSeparator();
        auto *shot = machine->addAction(themed("camera-photo", QStyle::SP_DialogSaveButton), tr("Save a &screenshot…"));
        shot->setShortcut(QKeySequence(tr("Ctrl+S")));
        connect(shot, &QAction::triggered, this, [this] {
            QImage img = screen->image();
            if (img.isNull())
                return;
            QString dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
            QString name = QStringLiteral("%1/%2 %3.png").arg(dir, title, QDateTime::currentDateTime().toString("yyyy-MM-dd HH.mm.ss"));
            QString f = QFileDialog::getSaveFileName(this, tr("Save a screenshot"), name, tr("PNG pictures (*.png)"));
            if (!f.isEmpty() && !img.save(f))
                QMessageBox::warning(this, windowTitle(), tr("Could not write %1").arg(f));
        });
        auto *copy = machine->addAction(themed("edit-copy", QStyle::SP_FileIcon), tr("&Copy the screen"));
        copy->setShortcut(QKeySequence::Copy);
        connect(copy, &QAction::triggered, this, [this] {
            if (!screen->image().isNull())
                QApplication::clipboard()->setImage(screen->image());
        });
        machine->addSeparator();
        // one zip for a bug report: versions, hardware file, settings, logs, chips and crash reports, private details taken out (report.h)
        auto *report = machine->addAction(themed("document-export", QStyle::SP_DialogSaveButton), tr("&Export printer report…"));
        report->setToolTip(tr("A zip file for a bug report: you see its contents first, with private details removed"));
        connect(report, &QAction::triggered, this, [this] { exportReport(); });
        machine->addSeparator();
        auto *closeAct = machine->addAction(tr("Close the &window"));
        closeAct->setShortcut(QKeySequence::Close);
        connect(closeAct, &QAction::triggered, this, &QWidget::close);

        auto *view = menuBar()->addMenu(tr("&View"));
        view->setToolTipsVisible(true);
        auto *zooms = new QActionGroup(this);
        auto scale = [this, view, zooms](const QString &label, double z) {
            auto *a = view->addAction(label);
            a->setCheckable(true);
            a->setChecked(z == zoom);
            zooms->addAction(a);
            connect(a, &QAction::triggered, this, [this, z] { setZoom(z); });
            return a;
        };
        scale(tr("Screen fits its pane"), 0)->setToolTip(tr("As large as the pane allows, keeping its proportions"));
        scale(tr("Screen at exact 1:1 pixels"), 1)->setToolTip(tr("Each pixel of the printer's screen is one pixel here"));
        for (double z : {1.5, 2.0, 3.0})
            scale(tr("Screen at %1 %").arg(int(z * 100)), z);
        view->addSeparator();
        auto *onTop = view->addAction(tr("Keep above other windows"));
        onTop->setCheckable(true);
        connect(onTop, &QAction::triggered, this, [this](bool on) {
            setWindowFlag(Qt::WindowStaysOnTopHint, on);
            show();
        });
        // how the printer's screen is mounted (settings.h's mount): a tick at the turn chosen (showMount)
        mountMenu = view->addMenu(tr("Screen &mounted"));
        mountMenu->setToolTipsVisible(true);
        mountMenu->menuAction()->setVisible(false);     // (until the status says its screen can be turned)
        mountTurns = new QActionGroup(this);
        view->addSeparator();

        hands = menuBar()->addMenu(tr("At the &printer"));
        faultsMenu = menuBar()->addMenu(tr("F&aults"));     // (faults.h: filled once the printer's parts are known)
        buildJobMenu();
        network = menuBar()->addMenu(tr("&Network"));

        // -- the top: the printer's name and what it is doing; the layouts; Pause, Restart, Power off
        auto *bar = addToolBar(tr("Status"));
        bar->setObjectName("status");
        bar->setMovable(false);
        bar->setToolButtonStyle(Qt::ToolButtonTextOnly);
        bar->setStyleSheet(shell::sheet(look));
        auto *top = new QWidget;        // (one widget across the bar: its parts give way to each other in a narrow window)
        auto *tl = new QHBoxLayout(top);
        tl->setContentsMargins(0, 0, 8, 0);
        tl->setSpacing(8);
        auto *about = new QWidget;
        auto *al = new QHBoxLayout(about);
        al->setContentsMargins(8, 4, 8, 4);
        al->setSpacing(10);
        nameLabel = new QLabel;
        QFont nf = nameLabel->font();
        nf.setPixelSize(qRound(look.base * 1.25));
        nf.setWeight(QFont::DemiBold);
        nameLabel->setFont(nf);
        al->addWidget(nameLabel);
        pill = new QLabel;
        al->addWidget(pill);
        faultPill = new QLabel;     // "1 fault on" (amber), "1 fault armed" (blue): faults.h
        faultPill->hide();
        al->addWidget(faultPill);
        bootPill = new QLabel;      // "Started from nocry-rescue-k1.uImage, not its own system" (amber): showBootImage
        bootPill->hide();
        al->addWidget(bootPill);
        al->addStretch(1);
        tl->addWidget(about, 1);
        auto small = [look](const QString &text) {
            auto *l = new QLabel(text);
            QFont f = l->font();
            f.setPixelSize(look.small());
            f.setWeight(QFont::Medium);
            l->setFont(f);
            QPalette lp = l->palette();
            lp.setColor(QPalette::WindowText, look.softer);
            l->setPalette(lp);
            return l;
        };
        tl->addWidget(small(tr("Layout")));
        // The layouts, a round button each: the three that come with the program, this printer's
        // own ("Custom", once something was moved), those saved under a name, and "Save as…".
        // Those the window is too narrow for are in a menu at the row's end.
        layoutRow = new shell::ChipRow;
        layoutRow->setToolTip(tr("Which panels the window shows, and where"));
        layoutRow->onContext = [this](QAction *a, const QPoint &at) { layoutEntryMenu(a, at); };
        layoutRow->more->installEventFilter(this);
        layoutMenu = new QMenu(tr("&Layout"), this);
        layoutMenu->setToolTipsVisible(true);
        layoutMenu->installEventFilter(this);       // (a right click on a saved layout: Rename, Delete)
        view->addMenu(layoutMenu);
        tl->addWidget(layoutRow);
        panelMenu = new QMenu(tr("&Views"), this);      // (the panels and the tabs, each with a tick; also a right click's menu: createPopupMenu)
        panelMenu->setToolTipsVisible(true);
        view->addMenu(panelMenu);
        tl->addSpacing(6);
        for (QAction *a : {startAct, pauseAct, restart, off}) {
            auto *b = new QToolButton;
            b->setDefaultAction(a);
            b->setToolButtonStyle(Qt::ToolButtonTextOnly);
            b->setProperty("shell", "plain");
            tl->addWidget(b);
            // (an action not offered now - Start while it runs - takes no room)
            b->setVisible(a->isVisible() && a->isEnabled());
            connect(a, &QAction::changed, b, [a, b] { b->setVisible(a->isVisible() && a->isEnabled()); });
        }
        top->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        top->installEventFilter(this);      // (its width changed: fitTop)
        topRow = top;
        aboutBox = about;
        bar->addWidget(top);

        // -- a crashed chip: the banner across the window (crashbanner.h), a toolbar of its own under the top row,
        // not movable, not in the list of views: no arrangement of the panels hides it. Shown while there is
        // something to say (display).
        addToolBarBreak();
        crashBar = addToolBar(tr("Chip crash"));
        crashBar->setObjectName("crashbanner");
        crashBar->setMovable(false);
        crashBar->setFloatable(false);
        crashBar->setContextMenuPolicy(Qt::PreventContextMenu);
        crashBar->toggleViewAction()->setVisible(false);
        crashBar->setStyleSheet(QStringLiteral("QToolBar { border: 0; padding: 0; margin: 0; spacing: 0; }"));
        banner = new CrashBanner;
        banner->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        crashBar->addWidget(banner);
        crashBar->hide();
        banner->onFlash = [this](const QJsonObject &record) { flashAgain(record); };
        banner->onShowChips = [this](const QString &chip) { showChip(chip); };
        banner->onCopy = [this](const QString &chip) { copyCrashReport(chip); };
        banner->onLog = [this] { showPage("klipper"); };
        banner->onReport = [this](const QString &file) { openInPrinterFolder(file); };
        banner->onClosed = [this] { crashBar->hide(); };
        banner->onDismiss = [this](const QJsonObject &record) { dismissCrash(record); };
        // -- a fault the firmware reacted to (faults.h): a banner of its own under that one
        addToolBarBreak();
        faultBar = addToolBar(tr("Fault"));
        faultBar->setObjectName("faultbanner");
        faultBar->setMovable(false);
        faultBar->setFloatable(false);
        faultBar->setContextMenuPolicy(Qt::PreventContextMenu);
        faultBar->toggleViewAction()->setVisible(false);
        faultBar->setStyleSheet(QStringLiteral("QToolBar { border: 0; padding: 0; margin: 0; spacing: 0; }"));
        faultBanner = new FaultBanner;
        faultBar->addWidget(faultBanner);
        faultBar->hide();
        banner->onDebug = [this](const QString &chip) { ChipDebugDialog::open(this->id, chip, true, this); };
        banner->onRestartKlipper = [this] { restartKlipper(); };

        // -- at the printer
        handsDock = new QDockWidget(tr("At the printer"), this);
        handsDock->setObjectName("hands");
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        handsPanel = new QWidget;
        handsLayout = new QVBoxLayout(handsPanel);
        scroll->setWidget(handsPanel);
        handsDock->setWidget(scroll);
        addDockWidget(Qt::RightDockWidgetArea, handsDock);

        // -- faults (faults.h): the panel, the menu, the banner's buttons
        faultsDock = new QDockWidget(tr("Faults"), this);
        faultsDock->setObjectName("faults");
        faultsPanel = new FaultsPanel(id);
        faultsDock->setWidget(faultsPanel);
        addDockWidget(Qt::RightDockWidgetArea, faultsDock);
        faultsPanel->onChanged = [this] { poll(); };
        faultsPanel->onParts = [this] { faultsPanel->fillMenu(faultsMenu, faultsDock->toggleViewAction()); };
        faultsPanel->fillMenu(faultsMenu, faultsDock->toggleViewAction());
        faultBanner->onClear = [this](int n) { faultsPanel->clearFault(QString::number(n)); };
        faultBanner->onLog = [this] { showPage("klipper"); };
        faultBanner->onCut = [this] {
            if (QMessageBox::question(this, tr("Cut power"), tr("Cut power to the whole printer now, as if it were unplugged?")) == QMessageBox::Yes)
                faultsPanel->setNow(QStringLiteral("power=cut"));
        };

        // -- the machine
        machineDock = new QDockWidget(tr("Machine"), this);
        machineDock->setObjectName("machineview");
        auto *mw = new QWidget;
        auto *ml = new QVBoxLayout(mw);
        // the machine in 3D, or the bed from above (which needs no graphics card to speak of)
        auto *pictures = new QStackedWidget;
        solid = new Machine3D(id);
        plasticView = new plastic::Plastic(id, solid, this);       // (the simulated plastic: plastic.h)
        plan = new MachineView(id);
        pictures->addWidget(solid);
        pictures->addWidget(plan);
        pictures->setMinimumSize(280, 200);
        ml->addWidget(pictures, 1);
        lookClosely = new LookClosely;      // (a U1's dock close up, while the carriage is near one)
        ml->addWidget(lookClosely);
        auto *vrow = new QHBoxLayout;
        auto *views = new QComboBox;
        views->addItems(Machine3D::viewNames());
        views->addItem(tr("Flat, from above"));
        vrow->addWidget(views);
        auto *frame = new QCheckBox(tr("Machine"));
        frame->setToolTip(tr("Show the machine around the part"));
        frame->setChecked(true);
        vrow->addWidget(frame);
        // how the plastic is coloured: its filament's colour, by height, or (the simulated plastic: plastic.h) by deviation
        auto *byHeight = new QComboBox;
        byHeight->addItems({tr("Filament colour"), tr("By height"), tr("By deviation")});
        byHeight->setAccessibleName(tr("Colour the plastic"));
        byHeight->setToolTip(tr("How the printed plastic is coloured. By deviation: how far each outer wall is from the commanded path (Simulated plastic, in the Tweaks tab)"));
        vrow->addWidget(byHeight);
        auto *seeThrough = new QCheckBox(tr("See through"));
        seeThrough->setToolTip(tr("Draw the machine faintly so that nothing hides the print (all but the printing nozzle and the bed surface)"));
        // (SCRIBBLER_SEE_THROUGH=0|1: for the self-test's pictures, without touching the setting)
        seeThrough->setChecked(envSet("SEE_THROUGH") ? envInt("SEE_THROUGH") != 0
                                                                                : QSettings().value("printer-window/see-through", false).toBool());
        solid->setSeeThrough(seeThrough->isChecked());
        vrow->addWidget(seeThrough);
        vrow->addStretch(1);
        ml->addLayout(vrow);
        ml->addWidget(plasticView->bar);
        const int flat = views->count() - 1;
        views->setCurrentIndex(QSettings().value("printer-window/view", 0).toInt());
        auto pick = [this, pictures, frame, byHeight, seeThrough, flat](int i) {
            pictures->setCurrentIndex(i == flat ? 1 : 0);
            frame->setEnabled(i != flat);
            byHeight->setEnabled(i != flat);
            seeThrough->setEnabled(i != flat);
            if (i != flat)
                solid->setView(i);
            QSettings().setValue("printer-window/view", i);
        };
        connect(views, &QComboBox::activated, this, pick);
        pick(views->currentIndex());
        connect(frame, &QCheckBox::toggled, this, [this](bool on) { solid->setShowMachine(on); });
        connect(byHeight, &QComboBox::currentIndexChanged, this, [this](int i) {
            solid->setColourByHeight(i == 1);
            plasticView->setColour(i);
        });
        plasticView->onChanged = [this, byHeight] {
            // (by deviation: only with a simulated part to colour)
            if (auto *items = qobject_cast<QStandardItemModel *>(byHeight->model()))
                items->item(2)->setEnabled(plasticView->hasModel());
            if (byHeight->currentIndex() == 2 && !plasticView->hasModel())
                byHeight->setCurrentIndex(0);
        };
        plasticView->onSaid = [this](const QString &t) { statusBar()->showMessage(t, 20000); };
        if (envSet("BY_HEIGHT"))        // (SCRIBBLER_BY_HEIGHT=1: colour by height, 2 by deviation, for the self-test's pictures)
            QTimer::singleShot(envInt("BY_HEIGHT") == 2 ? 2500 : 0, this, [byHeight] { byHeight->setCurrentIndex(qBound(0, envInt("BY_HEIGHT"), 2)); });
        connect(seeThrough, &QCheckBox::toggled, this, [this](bool on) {
            solid->setSeeThrough(on);
            if (!envSet("SEE_THROUGH"))
                QSettings().setValue("printer-window/see-through", on);
        });
        auto *form = new QFormLayout;
        form->setVerticalSpacing(2);
        head = new QLabel;
        fed = new QLabel;
        probe = new QLabel;
        form->addRow(tr("Head"), head);
        form->addRow(tr("Filament laid"), fed);
        form->addRow(plasticView->wallsName, plasticView->walls);
        form->addRow(tr("Probe"), probe);
        probeRow = form;
        ml->addLayout(form);
        ledBox = new QWidget;
        ledLayout = new QVBoxLayout(ledBox);
        ledLayout->setContentsMargins(0, 0, 0, 0);
        ml->addWidget(ledBox);
        auto *clear = new QPushButton(tr("Clear the bed"));
        clear->setToolTip(tr("Takes the printed part off the bed, in every window and on the webcam"));
        connect(clear, &QPushButton::clicked, this, [this] {
            // the printer's, not this window's: every window and webcam takes it in (host/core bedclear.rs)
            const QJsonObject r = take(nvm_bed_clear(this->id.toUtf8().constData()));
            if (!r["ok"].toBool())
                statusBar()->showMessage(tr("Could not clear the bed: %1").arg(r["error"].toString()), 20000);
            plasticView->cleared();
        });
        auto *bedRow = new QHBoxLayout;
        bedRow->addWidget(clear);
        bedRow->addWidget(plasticView->exportButton);
        bedRow->addStretch(1);
        ml->addLayout(bedRow);
        machineDock->setWidget(mw);
        addDockWidget(Qt::RightDockWidgetArea, machineDock);

        // -- the graphs: temperatures, and speed against a real printer, over the whole run (graphs.h)
        graphsDock = new QDockWidget(tr("Graphs"), this);
        graphsDock->setObjectName("graphs");
        graphs = new RunGraphs;
        graphsDock->setWidget(graphs);
        addDockWidget(Qt::LeftDockWidgetArea, graphsDock);

        // -- the bed's shape (bedpanel.h)
        bedDock = new QDockWidget(tr("Bed"), this);
        bedDock->setObjectName("bed");
        bedPanel = new BedPanel;
        bedPanel->control = [this](const QString &words) { control(words, true); };
        bedDock->setWidget(bedPanel);
        addDockWidget(Qt::RightDockWidgetArea, bedDock);
        connect(hands->addAction(tr("Make the bed flat again")), &QAction::triggered, this, [this] { bedPanel->flat(); });

        // -- the controller chips one by one: program, where it came from, state; reset, power, another program (chips.h)
        chipsDock = new QDockWidget(tr("Chips"), this);
        chipsDock->setObjectName("chips");
        chipsView = new ChipsView(id);
        chipsView->printing = [this] { return jobState == "printing" || jobState == "paused"; };
        chipsView->onFlash = [this](const QJsonObject &record) { flashAgain(record); };
        chipsView->onReport = [this](const QString &file) { openInPrinterFolder(file); };
        chipsDock->setWidget(chipsView);
        addDockWidget(Qt::RightDockWidgetArea, chipsDock);
        chipsDock->hide();

        // -- the vibration recorder and its live graphs (vibration.h): in no layout of the program's
        // own; the first time it is shown, under the graphs (View > Views, Job > Record vibrations)
        vibDock = new QDockWidget(tr("Vibration"), this);
        vibDock->setObjectName("vibration");
        vibPane = new VibrationPane(id);
        auto *vibModes = new plastic::VibrationModes(vibPane);      // (with the simulated plastic's unrolled wall: plastic.h)
        plasticView->setModes(vibModes);
        vibDock->setWidget(vibModes);
        addDockWidget(Qt::LeftDockWidgetArea, vibDock);
        splitDockWidget(graphsDock, vibDock, Qt::Vertical);
        vibDock->hide();
        vibPane->onRecording = [this](bool on) {
            QSignalBlocker b(recordAct);
            recordAct->setChecked(on);
            vibSaid();
        };
        connect(vibDock, &QDockWidget::visibilityChanged, this, [this] { vibSaid(); });
        // -- the logic analyzer (capture.h): a tab among the pages, wide as a timeline wants; in no layout
        capDock = new QDockWidget(tr("Logic analyzer"), this);
        capDock->setObjectName("capture");
        capPane = new CapturePane(id);
        capDock->setWidget(capPane);
        addDockWidget(Qt::LeftDockWidgetArea, capDock);
        capDock->hide();

        // -- a line to give Klipper a command on, as on a console; Up brings back the ones sent
        commandDock = new QDockWidget(tr("Command"), this);
        commandDock->setObjectName("command");
        auto *cw = new QWidget;
        auto *cl = new QVBoxLayout(cw);
        auto *crow = new QHBoxLayout;
        gcodeLine = new QLineEdit;
        gcodeLine->setPlaceholderText(tr("G-code: G28, T1, M104 S200 …"));
        gcodeLine->setAccessibleName(tr("G-code command"));
        gcodeLine->setToolTip(tr("A command for the printer's Klipper, sent over its network when you press Enter"));
        gcodeLine->installEventFilter(this);
        crow->addWidget(gcodeLine, 1);
        auto *send = new QPushButton(tr("Send"));
        crow->addWidget(send);
        cl->addLayout(crow);
        gcodeAnswer = new QLabel;
        gcodeAnswer->setWordWrap(true);
        gcodeAnswer->setTextInteractionFlags(Qt::TextSelectableByMouse);
        cl->addWidget(gcodeAnswer);
        cl->addStretch(1);
        connect(send, &QPushButton::clicked, gcodeLine, &QLineEdit::returnPressed);
        connect(gcodeLine, &QLineEdit::returnPressed, this, [this] {
            const QString c = gcodeLine->text().trimmed();
            if (c.isEmpty() || !gcodeLine->isEnabled())
                return;
            gcodeSent.removeAll(c);
            gcodeSent.append(c);
            gcodeAt = gcodeSent.size();
            gcodeLine->clear();
            gcodeLine->setEnabled(false);
            gcodeAnswer->setText(tr("%1 …").arg(c));
            QByteArray i = this->id.toUtf8(), g = c.toUtf8();
            async(this, [i, g] { return take(nvm_gcode_json(i.constData(), g.constData())); }, [this, c](const QJsonObject &r) {
                gcodeLine->setEnabled(true);
                gcodeLine->setFocus();
                gcodeAnswer->setText(r["ok"].toBool() ? tr("%1: done").arg(c) : tr("%1: %2").arg(c, r["error"].toString()));
                if (klipperLog)
                    klipperLog->sent(c, r);
            });
        });
        commandDock->setWidget(cw);
        addDockWidget(Qt::RightDockWidgetArea, commandDock);

        // -- OpenAMS's Cortex Bridge and its AMS units (filament.h): a tab among the pages, wide as they are; shown
        // by the "Filament" layout, which is offered while the printer has a bridge (and in View > Views then)
        filamentDock = new QDockWidget(tr("Filament units"), this);
        filamentDock->setObjectName("filament");
        filamentView = new fil::FilamentUnits;
        filamentView->printer = id;
        filamentView->control = [this](const QString &words) { control(words); };
        filamentView->gcode = [this](const QString &g, std::function<void(const QJsonObject &)> then) {
            QByteArray i = this->id.toUtf8(), c = g.toUtf8();
            async(this, [i, c] { return take(nvm_gcode_json(i.constData(), c.constData())); }, [this, then](const QJsonObject &r) {
                then(r);
                poll();
            });
        };
        filamentDock->setWidget(filamentView);
        addDockWidget(Qt::LeftDockWidgetArea, filamentDock);
        filamentDock->hide();
        filamentDock->toggleViewAction()->setVisible(false);

        // the views in View's menu (and a right click's)
        panels = {machineDock, graphsDock, bedDock, handsDock, faultsDock, commandDock, chipsDock, vibDock, capDock, filamentDock};
        // (the tabs first, as they stand in the window, then the panels - all one kind of thing)
        QList<QDockWidget *> every = centre;
        every << panels;
        for (QDockWidget *d : std::as_const(every)) {
            panelMenu->addAction(d->toggleViewAction());
            watch(d);
        }
        if (envSet("SELFTEST_HANDS"))       // the other panel in front, for its picture
            QTimer::singleShot(1200, handsDock, [this] { handsDock->show(); handsDock->raise(); });

        // what the printer is doing (the job's line): at the left of the status line, as wide as it
        // leaves; cut with "…" only where even that is too short (whole in its tip). A passing
        // message (Starting…) is shown over it for its time.
        jobLabel = new shell::OneLine;
        statusBar()->addWidget(jobLabel, 1);
        // the tweaks that are on (less faithful than the printer, or speed-ups): shown while they are
        tweakLabel = new QLabel;
        tweakLabel->setTextFormat(Qt::RichText);
        statusBar()->addPermanentWidget(tweakLabel);
        // a recording of vibrations with its pane closed: said, and a click shows the pane again
        vibLabel = new QPushButton(tr("● Recording vibrations"));
        vibLabel->setFlat(true);
        vibLabel->setCursor(Qt::PointingHandCursor);
        vibLabel->setToolTip(tr("The vibration recorder is on, but its pane is closed. Click to show it (Stop is there)."));
        vibLabel->setStyleSheet(QStringLiteral("QPushButton { color: #d9534f; padding: 0 6px; }"));
        vibLabel->hide();
        connect(vibLabel, &QPushButton::clicked, this, [this] { showVibration(); });
        statusBar()->addPermanentWidget(vibLabel);
        abLabel = new QPushButton;
        abLabel->setFlat(true);
        abLabel->setCursor(Qt::PointingHandCursor);
        abLabel->setToolTip(tr("An input shaper comparison is running (on copies of a golden printer). Click to open it."));
        abLabel->setStyleSheet(QStringLiteral("QPushButton { padding: 0 6px; }"));
        abLabel->hide();
        connect(abLabel, &QPushButton::clicked, this, [this] { ShaperAbDialog::open(this->id, openPrinter); });
        statusBar()->addPermanentWidget(abLabel);
        // Restart Klipper, offered on the status line after a chip was flashed (offerRestartKlipper)
        restartKlipperNow = new QPushButton(klipperrestart::label());
        restartKlipperNow->setToolTip(klipperrestart::tip());
        restartKlipperNow->setCursor(Qt::PointingHandCursor);
        restartKlipperNow->hide();
        connect(restartKlipperNow, &QPushButton::clicked, this, [this] {
            restartKlipperNow->hide();
            restartKlipper();
        });
        statusBar()->addPermanentWidget(restartKlipperNow);
        // the temperatures, and the emulation's speed against a real printer's
        tempLabel = new QLabel;
        timeLabel = new QLabel;
        // (in a very narrow window they are cut short rather than the window kept wider)
        tempLabel->setMinimumWidth(1);
        timeLabel->setMinimumWidth(1);
        statusBar()->addPermanentWidget(tempLabel);
        statusBar()->addPermanentWidget(timeLabel);
        // the printer's speaker: its buzzer on this computer's sound card (sound.h)
        // (heard through the printer's own window, not through the manager's tab)
        if (!embedded) {
            soundButton = new SoundButton(id, [this](const QJsonObject &settings) {
                QByteArray i = this->id.toUtf8(), v = QJsonDocument(settings).toJson(QJsonDocument::Compact);
                async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [](const QJsonObject &) {});
            });
            statusBar()->addPermanentWidget(soundButton);
        }

        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this] { poll(); });
        t->start(500);
        poll();
        auto *jt = new QTimer(this);
        connect(jt, &QTimer::timeout, this, [this] {
            if (running && hasNetwork && !jobService.isEmpty() && !jobBusy && isVisible())
                lan("status", QString(), false);
        });
        jt->start(3000);
        // The window as it was left for this printer: its size, the layout chosen, and the
        // printer's own arrangement ("Custom"). Kept with the printer, in its folder on this
        // computer (never on the printer's disk); without it, as for watching a print.
        if (embedded) {
            embed(bar);
            return;
        }
        layoutFile = take(nvm_status_json(id.toUtf8().constData()))["dir"].toString();
        if (!layoutFile.isEmpty())
            layoutFile += QStringLiteral("/window-layout.json");
        QFile f(layoutFile);
        const QJsonObject kept = !layoutFile.isEmpty() && f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
        resize(1280, 800);
        restoreGeometry(QByteArray::fromBase64(kept["geometry"].toString().toLatin1()));
        custom = QByteArray::fromBase64(kept["custom"].toString().toLatin1());
        const QString preset = envValue("LAYOUT");      // (for pictures: screen, watch, debug, or a saved one's name with "named:" before it)
        chooseLayout(!preset.isEmpty() ? preset : kept["layout"].toString("watch"));
    }

    ~PrinterWindow() override { releasePorts(); }

    // the Vibration pane shown (where it was last), in front
    void showVibration()
    {
        vibDock->show();
        vibDock->raise();
    }
    // the status bar's word for a recording whose pane is closed
    void vibSaid()
    {
        if (vibLabel)
            vibLabel->setVisible(vibPane->isRecording() && !vibDock->isVisible());
    }

    // the Chips view in front, on this chip (the Hardware page's "Details")
    void showChip(const QString &name)
    {
        chipsDock->show();
        chipsDock->raise();
        if (!name.isEmpty())
            chipsView->choose(name);
    }

    // Flash again (the banner's, the Chips view's): the dialog; what was done on the status line
    void flashAgain(const QJsonObject &record)
    {
        FlashAgainDialog d(id, record, this);
        if (d.exec() != QDialog::Accepted)
            return;
        offerRestartKlipper(tr("%1 Klipper still reports the chip as lost until you restart Klipper.").arg(d.said));
        poll();
    }

    // Restart Klipper (FIRMWARE_RESTART: klipperrestart.h), what came of it on the status line
    void restartKlipper()
    {
        klipperrestart::run(this, id, [this](const QString &line, bool) {
            statusBar()->showMessage(line, 30000);
            poll();
        });
    }

    // a message on the status line with Restart Klipper beside it, for as long as the message stays
    void offerRestartKlipper(const QString &text)
    {
        statusBar()->showMessage(text, 60000);
        restartKlipperNow->show();
        QTimer::singleShot(60000, restartKlipperNow, [this] { restartKlipperNow->hide(); });
    }

    // Dismiss: the banner and the state beside the name are quiet for this crash of this chip, at once here and - kept by
    // the core for the run (nvm_crash_json "dismiss") - in the list and in every other window. They are back when the chip
    // runs again and then crashes again, or another chip does. The record, its report and the Chips view stay.
    void dismissCrash(const QJsonObject &record)
    {
        // (with it the chips the printer's computer resets together with this one - its supply switched, its reset line
        // pulled: one alert, not one after the other; the core's rule, crash.rs same_event)
        const QString chip = record["chip"].toString();
        const auto byBoard = [](const QJsonObject &r) {
            const QString why = r["loop"].toObject()["why"].toString();
            return r["kind"].toString() == "loop" && (why == "power" || why == "pin");
        };
        QStringList keys{shell::crashAlertKey(record)}, names{record["klipper_name"].toString(chip)};
        for (const QJsonValue &v : withFixture(statusShown)["chip_crashes"].toArray()) {
            const QJsonObject r = v.toObject();
            if (r["chip"].toString() != chip && byBoard(record) && byBoard(r) && r["loop"].toObject()["why"] == record["loop"].toObject()["why"]) {
                keys << shell::crashAlertKey(r);
                names << r["klipper_name"].toString(r["chip"].toString());
            }
        }
        for (const QString &k : std::as_const(keys))
            crashDismissed.insert(k);
        display(statusShown);
        statusBar()->showMessage((names.size() == 1 ? tr("Alert dismissed (%1); it returns if the chip fails again.") : tr("Alert dismissed (%1); it returns if one fails again.")).arg(names.join(QStringLiteral(", "))), 10000);
        if (!crashFixture().isEmpty())
            return;     // (the self-test's pictures: no record in the core)
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "dismiss"}, {"chip", chip}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_crash_json(i.constData(), j.constData())); }, [this, keys](const QJsonObject &r) {
            if (r["ok"].toBool())
                return;
            // (not kept: said, and the alert is shown again as long as it lasts)
            for (const QString &k : keys)
                crashDismissed.remove(k);
            display(statusShown);
            statusBar()->showMessage(tr("The alert could not be dismissed: %1").arg(r["error"].toString()), 10000);
        });
    }

    // Copy details: the chip's crash report, as text (nvm_crash_json "report")
    void copyCrashReport(const QString &chip)
    {
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "report"}, {"chip", chip}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_crash_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            if (r["ok"].toBool())
                QGuiApplication::clipboard()->setText(r["text"].toString());
            else
                statusBar()->showMessage(tr("The crash report could not be read: %1").arg(r["error"].toString()), 10000);
        });
    }

    // a file in the printer's folder ("crash-reports/....txt"), opened as the desktop opens it
    void openInPrinterFolder(const QString &file)
    {
        if (!crashDir.isEmpty() && !file.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(crashDir).filePath(file)));
    }

    // a file written (the report): said on the status line, with "Show in folder" beside it for a minute
    void saved(const QString &said, const QString &file)
    {
        statusBar()->showMessage(said, 60000);
        auto *b = new QPushButton(tr("Show in folder"));
        b->setFlat(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setStyleSheet(QStringLiteral("QPushButton { color: %1; padding: 0 6px; }").arg(shell::look().link.name()));
        connect(b, &QPushButton::clicked, this, [file] { QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).absolutePath())); });
        statusBar()->insertPermanentWidget(0, b);      // (a passing message hides the line's other widgets: this one stays)
        QTimer::singleShot(60000, b, &QObject::deleteLater);
    }

    // the export dialog (report.h): Machine > Export printer report…
    void exportReport()
    {
        ReportDialog::showFor(id, title, this, [this](const QString &said, const QString &file) { saved(said, file); });
    }

    // The manager's Screen tab: the screen with what can be done at the printer beside it and
    // the logs under it (Klipper, the serial console, the shell, adb), each where it is. No
    // menus, no rows of buttons, no shortcuts of its own (they would act in the manager's window);
    // the views that are the printer's own window's alone are there but never shown, and the
    // pictures of the machine do not follow the printer.
    void embed(QToolBar *bar)
    {
        menuBar()->hide();
        bar->hide();
        statusBar()->hide();        // (the manager's header and Settings say what its line would)
        for (QAction *a : findChildren<QAction *>())
            a->setShortcut(QKeySequence());
        for (QWidget *w : {static_cast<QWidget *>(solid), static_cast<QWidget *>(plan)})
            for (QTimer *t : w->findChildren<QTimer *>())
                t->stop();
        QList<QDockWidget *> every = centre;
        every << panels;
        for (QDockWidget *d : std::as_const(every)) {
            d->setFeatures(QDockWidget::NoDockWidgetFeatures);
            removeDockWidget(d);
        }
        QDockWidget *screenDock = byName["screen"];
        addDockWidget(Qt::LeftDockWidgetArea, screenDock);
        splitDockWidget(screenDock, handsDock, Qt::Horizontal);
        QDockWidget *first = nullptr, *last = nullptr;
        for (QDockWidget *d : std::as_const(centre)) {
            const QString name = byName.key(d);
            if (name != "klipper" && !termOf.contains(name))
                continue;
            if (!first) {
                addDockWidget(Qt::BottomDockWidgetArea, d);
                first = d;
            } else {
                addDockWidget(Qt::BottomDockWidgetArea, d);
                tabifyDockWidget(last, d);
            }
            last = d;
            d->show();
        }
        screenDock->setTitleBarWidget(new QWidget(screenDock));     // (the tab says "Screen" already)
        screenDock->show();
        handsDock->show();
        embedUnder = first;
        // (again once the tab has given it its size: the first time it has the size of a window of its own)
        for (int after : {0, 250})
            QTimer::singleShot(after, this, [this, first] {
                shareEmbedded();
                if (first)
                    first->raise();
                settled = true;
            });
    }

    // The manager's Screen tab: the screen's share of the height and of the width. Asked for again
    // whenever the tab's size changes: the views under the screen keep their height in pixels
    // otherwise, so that sizes given while this still had a window's own size (800 high) left the
    // screen less than half of a 768-pixel window.
    void shareEmbedded()
    {
        QDockWidget *screenDock = byName["screen"];
        resizeDocks({screenDock, handsDock}, {width() * 64 / 100, width() * 36 / 100}, Qt::Horizontal);
        if (embedUnder) {
            // (two thirds here: with the tabs' row and the manager's line under it, about 60 % of the tab)
            const int top = int(height() * embedShare);
            resizeDocks({screenDock, embedUnder}, {top, height() - top}, Qt::Vertical);
        }
    }

    // The top row in the width there is: the name and its state whole, and as many of the
    // layouts' buttons as there is room for beside them (the rest under "More").
    void fitTop()
    {
        if (!topRow)
            return;
        QLayout *tl = topRow->layout();
        int used = tl->contentsMargins().left() + tl->contentsMargins().right(), n = 0;
        for (int i = 0; i < tl->count(); i++) {
            QLayoutItem *it = tl->itemAt(i);
            if (it->widget() && it->widget()->isHidden())
                continue;
            n++;
            if (it->widget() != layoutRow && it->widget() != aboutBox)
                used += it->sizeHint().width();
        }
        used += tl->spacing() * qMax(0, n - 1);
        const int room = topRow->width() - used - aboutBox->sizeHint().width();
        const int w = qBound(layoutRow->minimumSizeHint().width(), room, qMax(layoutRow->minimumSizeHint().width(), layoutRow->sizeHint().width()));
        // (at most that wide, not fixed at it: else the window could not be made narrower than
        // the row is now, and the row would never be asked to give way)
        if (w != layoutRow->maximumWidth())
            layoutRow->setMaximumWidth(w);
    }

    // The layouts' menu, made again when the saved ones change: the chosen one ticked
    void fillLayouts()
    {
        layoutMenu->clear();
        auto *group = new QActionGroup(layoutMenu);
        auto entry = [this, group](const QString &key, const QString &label) {
            auto *a = layoutMenu->addAction(label);
            a->setCheckable(true);
            a->setChecked(key == layout);
            a->setData(key);
            group->addAction(a);
            connect(a, &QAction::triggered, this, [this, key] { chooseLayout(key); });
            return a;
        };
        const QPair<QString, QString> builtIn[] = {{"screen", tr("Screen only")}, {"watch", tr("Watch a print")}, {"debug", tr("Test and debug")}};
        for (const auto &p : builtIn)
            entry(p.first, p.second);
        if (hasUnits || layout == "filament")
            entry(QStringLiteral("filament"), tr("Filament"))->setToolTip(tr("The filament units beside the machine: the AMS units, their bays and spools, the path to the head"));
        if (layout == "custom" || !custom.isEmpty())
            entry("custom", tr("Custom"))->setToolTip(tr("This printer's own arrangement, saved when you move something in its window"));
        QSettings set;
        set.beginGroup("layouts");
        const QStringList names = set.childKeys();
        for (const QString &n : names)
            entry("named:" + n, n)->setToolTip(tr("A saved layout, available in every printer's window. Right-click to rename or delete."));
        auto *save = layoutMenu->addAction(tr("Save as…"));
        save->setToolTip(tr("Save the current panel arrangement under a name, for every printer's window"));
        connect(save, &QAction::triggered, this, [this] { saveLayoutAs(); });
        layoutRow->setActions(layoutMenu->actions());
        fitTop();
    }

    // Choose a layout: one that comes with the program, this printer's own, or a saved one
    // ("named:NAME": for every printer's window; a panel it names that this printer has not is
    // passed over, one it does not name stays as it is)
    void chooseLayout(QString key)
    {
        if (layout == "custom" && settled)
            custom = saveState(2);      // (kept for coming back to)
        settled = false;
        if (key.startsWith("named:")) {
            const QByteArray state = QSettings().value("layouts/" + key.mid(6)).toByteArray();
            if (state.isEmpty() || !restoreState(state, 2))
                key = QStringLiteral("watch");
        } else if (key == "custom") {
            if (custom.isEmpty() || !restoreState(custom, 2)) {
                if (layout.isEmpty())
                    applyLayout("watch");       // (nothing of its own yet: it begins as this)
            }
        } else if (key != "screen" && key != "watch" && key != "debug" && key != "filament") {
            key = QStringLiteral("watch");
        }
        if (key == "screen" || key == "watch" || key == "debug" || key == "filament")
            applyLayout(key);
        layout = key;
        fillLayouts();
        // (changes are the user's again once the panels are in their places)
        QTimer::singleShot(300, this, [this] { settled = true; });
    }

    // Something in the window was moved, shown, hidden, resized or pulled out by hand: the
    // arrangement is this printer's own from now on
    void changedByHand()
    {
        if (!settled || layout == "custom" || embedded)
            return;
        layout = QStringLiteral("custom");
        fillLayouts();
    }

    // A view that is one of a group of tabs has its tab for a title, and no title bar under the
    // tabs as well; it is dragged by its tab, and closed in View or a right click's menu. Alone in its
    // place, or a window of its own, it has the title bar (with the buttons to pull it out and to
    // close it; a double click on it puts a window back).
    void tidyTitles()
    {
        for (QDockWidget *d : findChildren<QDockWidget *>()) {
            if (embedded && d == byName.value("screen"))
                continue;
            bool tab = false;
            if (!d->isFloating())
                for (QDockWidget *o : tabifiedDockWidgets(d))
                    tab = tab || o->toggleViewAction()->isChecked();
            QWidget *bar = d->titleBarWidget();
            if (tab == (bar != nullptr))
                continue;
            d->setTitleBarWidget(tab ? new QWidget(d) : nullptr);
            delete bar;
        }
    }
    void tidySoon()
    {
        if (tidying)
            return;
        tidying = true;
        QTimer::singleShot(0, this, [this] {
            tidying = false;
            tidyTitles();
        });
    }

    void watch(QDockWidget *d)
    {
        connect(d, &QDockWidget::topLevelChanged, this, [this] { changedByHand(); tidySoon(); });
        connect(d, &QDockWidget::dockLocationChanged, this, [this] { changedByHand(); tidySoon(); });
        connect(d, &QDockWidget::visibilityChanged, this, [this] { tidySoon(); });
        // shown from View: back where it was when it was hidden (Qt keeps its place), and in
        // front there if that is a group of tabs
        connect(d->toggleViewAction(), &QAction::triggered, this, [this, d](bool on) {
            if (on)
                QTimer::singleShot(0, d, [d] { d->raise(); });
            changedByHand();
        });
        // (closed by its own button)
        connect(d->toggleViewAction(), &QAction::toggled, this, [this] { changedByHand(); });
        d->installEventFilter(this);        // (a right click on its title: viewsMenu)
    }

    // The view a right click at `at` (the window's own coordinates) is on: a tab of a group of
    // tabs, or the group's strip beside its tabs (then the tab in front)
    QDockWidget *tabGroupAt(const QPoint &at)
    {
        auto *bar = qobject_cast<QTabBar *>(childAt(at));
        if (!bar || bar->parentWidget() != this || bar->count() == 0)
            return nullptr;
        int i = bar->tabAt(bar->mapFrom(this, at));
        if (i < 0)
            i = bar->currentIndex();
        // (Qt keeps each tab's panel in its data; else it is known by its title)
        const quintptr data = bar->tabData(i).value<quintptr>();
        for (QDockWidget *d : findChildren<QDockWidget *>())
            if (quintptr(d) == data)
                return d;
        for (QDockWidget *d : findChildren<QDockWidget *>())
            if (d->windowTitle() == bar->tabText(i) && !d->isFloating() && d->toggleViewAction()->isChecked())
                return d;
        return nullptr;
    }

    // A right click on a group of tabs (on a tab or beside them) or on a panel's title: every
    // view with a tick where it is shown. Ticked here, a hidden view comes in as one more tab of
    // that group (beside that panel); one shown elsewhere stays where it is, and unticked it is
    // hidden, as in View.
    void viewsMenu(QDockWidget *group, const QPoint &at)
    {
        QMenu m(this);
        m.setToolTipsVisible(true);
        QList<QDockWidget *> every = centre;
        every << panels;
        for (QDockWidget *d : std::as_const(every)) {
            QAction *a = m.addAction(d->windowTitle());
            a->setCheckable(true);
            a->setChecked(d->toggleViewAction()->isChecked());
            a->setToolTip(d->toggleViewAction()->toolTip());
            connect(a, &QAction::triggered, this, [this, d, group](bool on) {
                if (!on || group->isFloating()) {
                    d->toggleViewAction()->trigger();       // (hidden; or, beside a window of its own, back where it was)
                    return;
                }
                d->setFloating(false);
                tabifyDockWidget(group, d);
                d->show();
                QTimer::singleShot(0, d, [d] { d->raise(); });
                changedByHand();
            });
        }
        m.exec(at);
    }

    // A view pulled out as a window of its own, or put back, from code. (A view that is a tab
    // behind another is hidden by the tabs: Qt keeps it hidden when it becomes a window, so it
    // is shown again here, at a size and a place that can be seen.)
    void floatView(QDockWidget *d, bool on)
    {
        d->show();
        d->setFloating(on);
        if (!on)
            return;
        QTimer::singleShot(0, d, [this, d] {
            if (!d->isFloating())
                return;
            const QRect all = QWidget::screen() ? QWidget::screen()->availableGeometry() : QRect(0, 0, 1280, 800);
            QRect g = d->geometry();
            // (a view's own hint is small where it scrolls: room enough to use it)
            g.setSize(g.size().expandedTo(d->sizeHint()).expandedTo(QSize(580, 520)).boundedTo(all.size()));
            if (!all.contains(g.topLeft()) || !all.intersects(g))
                g.moveTopLeft(geometry().topLeft() + QPoint(60, 90));
            d->setGeometry(g);
            d->show();
            d->raise();
        });
    }

    void saveLayoutAs()
    {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save layout as"), tr("A name for this layout. It will be available in every printer's window."),
                                                   QLineEdit::Normal, layout.startsWith("named:") ? layout.mid(6) : QString(), &ok).trimmed().remove('/');
        if (!ok || name.isEmpty())
            return;
        QSettings set;
        if (set.contains("layouts/" + name) && !sure(this, windowTitle(), tr("Replace the layout \"%1\"?").arg(name), tr("A layout with that name already exists."), tr("Replace it")))
            return;
        set.setValue("layouts/" + name, saveState(2));
        if (layout == "custom")
            custom = saveState(2);
        layout = "named:" + name;
        fillLayouts();
    }

    // a saved layout's own menu (a right click on it in the layouts' menu)
    void layoutEntryMenu(QAction *entry, const QPoint &at)
    {
        const QString key = entry->data().toString();
        if (!key.startsWith("named:"))
            return;
        const QString name = key.mid(6);
        QMenu m(this);
        QAction *rename = m.addAction(tr("Rename…")), *del = m.addAction(tr("Delete…"));
        QAction *got = m.exec(at);
        QSettings set;
        if (got == rename) {
            bool ok = false;
            const QString to = QInputDialog::getText(this, tr("Rename the layout"), tr("New name"), QLineEdit::Normal, name, &ok).trimmed().remove('/');
            if (!ok || to.isEmpty() || to == name || set.contains("layouts/" + to))
                return;
            set.setValue("layouts/" + to, set.value("layouts/" + name));
            set.remove("layouts/" + name);
            if (layout == key)
                layout = "named:" + to;
        } else if (got == del) {
            if (!sure(this, windowTitle(), tr("Delete the layout \"%1\"?").arg(name), tr("It is removed from every printer's window. Windows that use it keep their current panels."), tr("Delete the layout")))
                return;
            set.remove("layouts/" + name);
            if (layout == key)
                layout = QStringLiteral("custom");
        } else {
            return;
        }
        layoutMenu->close();
        layoutRow->more->close();
        fillLayouts();
    }

    // what is kept with the printer of its window
    void keepLayout()
    {
        if (layoutFile.isEmpty())
            return;
        if (layout == "custom")
            custom = saveState(2);
        QSaveFile f(layoutFile);
        if (!f.open(QIODevice::WriteOnly))
            return;
        f.write(QJsonDocument(QJsonObject{{"layout", layout}, {"custom", QString::fromLatin1(custom.toBase64())},
                                          {"geometry", QString::fromLatin1(saveGeometry().toBase64())}}).toJson());
        f.commit();
    }

    // One of the layouts: which panels there are and where. "screen": the pages of the middle
    // alone; "watch": with the machine beside them and the graphs under them; "debug": all.
    void applyLayout(const QString &name)
    {
        const bool side = name != "screen", all = name == "debug", units = name == "filament";
        QList<QDockWidget *> every = centre;
        every << panels;
        for (QDockWidget *d : std::as_const(every)) {
            d->setFloating(false);
            removeDockWidget(d);
        }
        // (the graphs under the first tab before the others join it: after, they would be one more tab)
        addDockWidget(Qt::LeftDockWidgetArea, centre[0]);
        splitDockWidget(centre[0], graphsDock, Qt::Vertical);
        for (qsizetype i = 1; i < centre.size(); i++) {
            addDockWidget(Qt::LeftDockWidgetArea, centre[i]);
            tabifyDockWidget(centre[i - 1], centre[i]);
        }
        for (QDockWidget *d : std::as_const(centre))
            d->show();
        // (at the right: the machine, under it the bed and the hands as tabs, then the command
        // line. In a low window those two are tabs with the graphs instead. The machine's 3D
        // picture is not put in a group of tabs here: dragging a tab out of a group it is in
        // pulled the machine out instead, seen with Qt 6.12 on X11.)
        const bool low = all && height() < 900;
        addDockWidget(Qt::RightDockWidgetArea, machineDock);
        if (low) {
            tabifyDockWidget(graphsDock, bedDock);
        } else {
            addDockWidget(Qt::RightDockWidgetArea, bedDock);
        }
        tabifyDockWidget(bedDock, handsDock);
        tabifyDockWidget(handsDock, faultsDock);
        // (the chips: a tab among the pages, wide as they are; not shown by any layout - View > Views, a right click, the Hardware page's "Details")
        tabifyDockWidget(centre.last(), chipsDock);
        chipsDock->setVisible(false);
        // (the vibration recorder: under the graphs, not shown by any layout - View > Views, Job > Record vibrations)
        addDockWidget(Qt::LeftDockWidgetArea, vibDock);
        splitDockWidget(graphsDock, vibDock, Qt::Vertical);
        vibDock->setVisible(false);
        tabifyDockWidget(centre.last(), capDock);
        capDock->setVisible(false);
        // (the filament units: a tab among the pages; in front in the "Filament" layout, which has no graphs)
        tabifyDockWidget(centre.last(), filamentDock);
        filamentDock->setVisible(units);
        addDockWidget(Qt::RightDockWidgetArea, commandDock);
        machineDock->setVisible(side);
        graphsDock->setVisible(side && !units);
        bedDock->setVisible(all);
        handsDock->setVisible(all);
        faultsDock->setVisible(all);
        commandDock->setVisible(all);
        // (the sizes, and the tab in front, once the panels are in their places)
        QTimer::singleShot(0, this, [this, all, low, units] {
            const int w = width(), h = height();
            resizeDocks({centre[0], machineDock}, {w * 60 / 100, w * 40 / 100}, Qt::Horizontal);
            resizeDocks({centre[0], graphsDock}, {h * (low ? 58 : 68) / 100, h * (low ? 42 : 32) / 100}, Qt::Vertical);
            if (all && !low)
                resizeDocks({machineDock, bedDock, commandDock}, {h * 46 / 100, h * 42 / 100, h * 12 / 100}, Qt::Vertical);
            else if (all)
                resizeDocks({machineDock, commandDock}, {h * 84 / 100, h * 16 / 100}, Qt::Vertical);
            (low ? graphsDock : bedDock)->raise();
            centre[0]->raise();
            if (units) {
                resizeDocks({filamentDock, machineDock}, {w * 63 / 100, w * 37 / 100}, Qt::Horizontal);
                filamentDock->raise();
            }
        });
    }

    // The screen's scale: 0, as large as its pane allows in its own proportions; else so many
    // pixels here for one of the printer's (1: exactly its pixels), scrolled where the pane is smaller
    void setZoom(double z)
    {
        zoom = z;
        screen->setZoom(z);
        screen->setMinimumSize(z > 0 ? screen->sizeHint() : QSize(160, 120));
    }

    // A page of the middle: a panel in the group of tabs, under a name ("screen", "klipper", a
    // serial port's ...) by which showPage and the tests know it
    QDockWidget *addPage(const QString &name, const QString &title, QWidget *w, const QString &tip = QString())
    {
        auto *d = new QDockWidget(title, this);
        d->setObjectName("page-" + name);
        d->setWidget(w);
        d->toggleViewAction()->setToolTip(tip);
        addDockWidget(Qt::LeftDockWidgetArea, d);
        if (!centre.isEmpty())
            tabifyDockWidget(centre.last(), d);
        centre << d;
        byName.insert(name, d);
        connect(d, &QDockWidget::visibilityChanged, this, [this, name](bool on) {
            if (!on || !settled)
                return;
            front = name;       // (the page last come to the front)
            if (!this->embedded)
                QSettings().setValue("printer-window/page/" + this->id, name);
            if (termOf.contains(name))
                termOf[name]->setFocus();
        });
        return d;
    }

    void fitToScreen()
    {
        if (zoom > 0)       // (the picture's size may have changed)
            screen->setMinimumSize(screen->sizeHint());
        if (embedded)
            return;
        if (isMaximized() || isFullScreen() || !byName["screen"]->isVisible() || byName["screen"]->isFloating())
            return;
        if (knobPanel) {
            // a small screen with its knob under it: the window keeps its width, and is made as
            // high as the picture needs at the whole scale its width allows (up to four times),
            // with the knob under it - and the touch screen above it, as wide as the window is
            const QSize dots = screen->knobDots();
            const int k = qBound(1, (screenPage->width() - 8) / dots.width(), 4);
            const int gap = qMax(0, screenGrid->verticalSpacing());
            const int want = dots.height() * k + 8 + knobPanel->sizeHint().height() + gap
                             + (touchView ? touchView->heightForWidth(screenPage->width()) + gap : 0);
            resize(width(), height() + want - screenPage->height());
            return;
        }
    }

    // A printer whose own small screen has a knob (the description has such a display: the SV08's
    // LCD): the knob under the picture, to turn and press.
    void showKnob(const QJsonObject &s)
    {
        if (!s["knob"].toBool())
            return;
        if (!knobPanel) {
            // the picture and the knob under it, together in the middle of the room; with the
            // SV08's HDMI touch screen as well (status "touch_screen": its endpoint), that above
            // them, as wide as the room and as high as its picture then is - one column, so the
            // window is no wider than with the LCD alone
            knobPanel = new KnobPanel(screen);
            screen->setKnob(true);
            screenGrid->removeWidget(screen);
            int row = 0;
            screenGrid->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), row++, 0);
            if (s["touch_screen"].isString()) {
                touchView = new ScreenView(id, nullptr, s["touch_screen"].toString());
                touchView->setFallbackSize(QSize(800, 480));
                touchView->setFitWidth(true);
                touchView->setToolTip(tr("The HDMI touch screen (KlipperScreen); the mouse acts as your finger"));
                touchView->onResize = [this] { fitToScreen(); };
                screenGrid->addWidget(touchView, row++, 0);
            }
            screenGrid->addWidget(screen, row++, 0);
            screenGrid->addWidget(knobPanel, row++, 0);
            screenGrid->addItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding), row, 0);
            screenGrid->setRowStretch(0, 1);
            screenGrid->setRowStretch(row, 1);
            QTimer::singleShot(0, this, [this] { fitToScreen(); });
        }
        knobPanel->setRunning(running && !s["paused"].toBool());
        const QJsonObject beeper = s["printer"].toObject()["beeper"].toObject();
        knobPanel->setBeeper(running && beeper["on"].toBool(), running ? beeper["beeps"].toInt() : 0);
    }

    // a finger on the screen for a moment, at x, y from 0 to 1 across it (the selftest)
    void tap(double x, double y)
    {
        QPointF at(screen->width() * x, screen->height() * y);
        QMouseEvent down(QEvent::MouseButtonPress, at, screen->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(screen, &down);
        QTimer::singleShot(150, screen, [this, at] {
            QMouseEvent up(QEvent::MouseButtonRelease, at, screen->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(screen, &up);
        });
    }

    QString id;
    const bool embedded = false;        // the manager's Screen tab, not a window
    QDockWidget *embedUnder = nullptr;  // there: the first of the views under the screen
    double embedShare = 0.67;           // and the screen's share of the height

protected:
    // Up and Down in the command line go through the commands sent before
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == gcodeLine && e->type() == QEvent::KeyPress && !gcodeSent.isEmpty()) {
            const int key = static_cast<QKeyEvent *>(e)->key();
            if (key == Qt::Key_Up || key == Qt::Key_Down) {
                gcodeAt = qBound(0, gcodeAt + (key == Qt::Key_Up ? -1 : 1), int(gcodeSent.size()));
                gcodeLine->setText(gcodeAt < gcodeSent.size() ? gcodeSent[gcodeAt] : QString());
                return true;
            }
        }
        if (o == topRow && e->type() == QEvent::Resize)
            fitTop();
        // a right click on a panel's title (docked, or a window of its own), not on what is in it
        if (e->type() == QEvent::ContextMenu && !embedded)
            if (auto *d = qobject_cast<QDockWidget *>(o); d && d->widget()) {
                auto *c = static_cast<QContextMenuEvent *>(e);
                if (!d->widget()->geometry().contains(c->pos())) {
                    viewsMenu(d, c->globalPos());
                    return true;
                }
            }
        if ((o == layoutMenu || o == layoutRow->more) && (e->type() == QEvent::MouseButtonRelease || e->type() == QEvent::MouseButtonPress)) {
            auto *m = static_cast<QMouseEvent *>(e);
            if (m->button() == Qt::RightButton) {
                if (QAction *a = static_cast<QMenu *>(o)->actionAt(m->pos()); a && e->type() == QEvent::MouseButtonRelease)
                    layoutEntryMenu(a, m->globalPosition().toPoint());
                return true;
            }
        }
        return QMainWindow::eventFilter(o, e);
    }

    // A right click on a group of tabs: the views, to add one there or take one away (viewsMenu)
    void contextMenuEvent(QContextMenuEvent *e) override
    {
        if (QDockWidget *d = embedded ? nullptr : tabGroupAt(e->pos())) {
            viewsMenu(d, e->globalPos());
            e->accept();
            return;
        }
        QMainWindow::contextMenuEvent(e);
    }
    // ... elsewhere on the window's frame (the top row): View's list of the views
    QMenu *createPopupMenu() override
    {
        if (embedded)
            return nullptr;
        auto *m = new QMenu(this);
        m->setToolTipsVisible(true);
        m->addActions(panelMenu->actions());
        return m;
    }

    // A boundary between panels dragged (the mouse pressed on the window itself and let go with
    // a panel another size): the arrangement is the user's own
    bool event(QEvent *e) override
    {
        if (e->type() == QEvent::MouseButtonPress)
            sizesAtPress = panelSizes();
        const bool r = QMainWindow::event(e);
        if (e->type() == QEvent::MouseButtonRelease && !sizesAtPress.isEmpty()) {
            if (sizesAtPress != panelSizes()) {
                changedByHand();
                if (embedded && height() > 0)       // (the boundary under the screen dragged: kept at that share)
                    embedShare = qBound(0.2, double(byName["screen"]->height()) / height(), 0.9);
            }
            sizesAtPress.clear();
        }
        if (embedded && settled && e->type() == QEvent::Resize)
            QTimer::singleShot(0, this, [this] { shareEmbedded(); });
        return r;
    }
    QList<QSize> panelSizes() const
    {
        QList<QSize> sizes;
        for (const QDockWidget *d : findChildren<QDockWidget *>())
            sizes << (d->isVisible() ? d->size() : QSize());
        return sizes;
    }

    void closeEvent(QCloseEvent *e) override
    {
        if (!quiet)         // (not a test's or a script's closing)
            keepLayout();
        if (!running || quiet) {
            releasePorts();
            e->accept();
            return;
        }
        QMessageBox box(QMessageBox::Question, windowTitle(), tr("Close this window? The printer is still running."), QMessageBox::NoButton, this);
        box.setInformativeText(tr("It keeps running without its window; reopen the window from the launcher's list."));
        auto *keep = box.addButton(tr("Close, keep it running"), QMessageBox::AcceptRole);
        auto *off = box.addButton(tr("Power off and close"), QMessageBox::DestructiveRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(keep);
        box.exec();
        if (box.clickedButton() == off)
            powerOff(false);
        else if (box.clickedButton() != keep)
            return e->ignore();
        releasePorts();
        e->accept();
    }
    // The window goes (it is hidden, kept for its next opening): the console and the shell are let
    // go of, so that scribbler console and scripts can have them. Nothing takes them again until asked.
    void releasePorts()
    {
        for (auto *p : std::as_const(serialPages))
            p->detach();
    }

public:
    bool quiet = false;      // close without asking (the selftest)
    void lookFrom(int view) { solid->setView(view); }       // for a picture; the chooser and what it remembers stay
    QImage viewPicture() { return solid->grabFramebuffer(); }  // the 3D view alone, for a picture
    void lookAt(const QVector3D &p, float d, float az, float el) { solid->setCamera(p, d, az, el); }
    void viewSize(int w, int h) { solid->setMinimumSize(w, h); }    // (for a larger picture of it)

    // The pages in the middle: "screen", and the board's serial ports the library names
    // ("console"; "shell" on a printer made with it). Each printer's window comes back on the
    // page it was left on.
    void addTerminals()
    {
        // Klipper's console: what it says and is told, through Moonraker
        klipperLog = new KlipperLog(id);
        klipperLog->onShowChips = [this](const QString &chip) { showChip(chip); };
        klipperLog->onReport = [this](const QString &file) { openInPrinterFolder(file); };
        addPage("klipper", tr("Klipper"), klipperLog, tr("Klipper's messages and the commands sent to it, as a web interface's console shows them (through Moonraker, while the printer is on a network)"));
        const QJsonArray have = take(nvm_terminals_json(id.toUtf8().constData()))["terminals"].toArray();
        for (const auto &v : have) {
            const QString port = v.toObject()["id"].toString();
            if (port == "adb") {
                // a shell through the printer's adb service: connected when asked, not by itself
                adbPage = new AdbPage(id);
                adbPage->openTab = [this] { addShellTab(); };
                terminals << adbPage->terminal;
                termOf.insert(port, adbPage->terminal);
                addPage(port, tr("adb"), adbPage, tr("A shell through the printer's adb service (added when the printer was created): connects on request"));
                continue;
            }
            auto *t = new SerialPage(id, port);
            serialPages << t;
            terminals << t->terminal;
            termOf.insert(port, t->terminal);
            addPage(port, port == "console" ? tr("Serial console") : port == "shell" ? tr("Shell") : v.toObject()["name"].toString(), t,
                    port == "console" ? tr("The board's serial console: Linux's boot messages and its login prompt. Attaches only on request; until then it shows the log.")
                                      : tr("scribbler's root shell on the board's spare serial port (added when the printer was created). Attaches only on request; until then it shows the log."));
        }
        if (adbPage) {
            // the printer's files beside this computer's, over the same connection as the adb page's shell
            filesPage = new FilesPage(id);
            filesPage->setMinimumHeight(220);      // (its two panes ask for 360: with the graphs under it the window could not be 768 high)
            addPage("files", tr("Files"), filesPage, tr("Copy files between this computer and the printer through its adb service: connects on request"));
        }
        // USB sticks in the printer's socket: an image file, a folder of this computer, a blank one
        usbPage = new UsbPage(id);
        attachSection = new AttachSection(id);     // adapters and units, under the sticks
        usbPage->addSection(attachSection);
        addPage("usb", tr("USB"), usbPage, tr("Plug a USB stick into the printer - an image file, a folder on this computer, or a new blank stick - while it runs or for its next start"));
        // the tweaks engine: saved per-printer settings we apply (fast heating, SimpleAF's heat soak, ...)
        tweaksPage = new TweaksPage(id);
        tweaksPage->onSettings = [this] { if (openSettings) openSettings(); };
        tweaksPage->onHardware = [this] { if (openHardware) openHardware(); };
        addPage("tweaks", tr("Tweaks"), tweaksPage, tr("Changes while the printer runs: settings sent to Klipper live, and how its controller chips run now (chosen on the manager's Hardware page). For all other settings, see the manager's Settings page."));
        showPage(QSettings().value("printer-window/page/" + id).toString());
    }
    // One more shell through the adb service, in a tab of its own ("adb 2", "adb 3", ...) that can be
    // closed: its own stream on the connection the adb page keeps. A terminal has one shell.
    void addShellTab()
    {
        auto *p = new AdbPage(id, true);
        p->openTab = [this] { addShellTab(); };
        const QString name = QStringLiteral("adb%1").arg(++shellTabs + 1);
        QDockWidget *d = addPage(name, tr("adb %1").arg(shellTabs + 1), p, tr("Another shell through the printer's adb service"));
        termOf.insert(name, p->terminal);
        // (a view like the others: in View after the other tabs, hidden and shown again with its shell)
        watch(d);
        panelMenu->insertAction(machineDock->toggleViewAction(), d->toggleViewAction());
        d->show();
        QTimer::singleShot(0, d, [d, p] {
            d->raise();
            p->terminal->setFocus();
        });
    }
    void showPage(const QString &page)
    {
        QDockWidget *d = byName.value(page);
        if (!d)
            return;
        d->show();
        d->raise();
        if (termOf.contains(page))
            termOf[page]->setFocus();
        if (page == "tweaks")
            tweaksPage->fetchSoon();
        if (page == "usb")
            usbPage->fetchSoon();
    }
    // For the selftest: "sound" click|volume N|say (the speaker button); on the terminal in front: "type" TEXT (with \r for Enter, \e Escape, \cX Ctrl+X),
    // "size" (tell the far end the window's size), "scroll" LINES, "page" NAME, "grab" FILE.png; "attach" /
    // "detach" (the Console's or Shell's buttons), "closewindow" / "showwindow" (the window closed and opened again);
    // "mount TURN" (View > Screen mounted), "mountmenu FILE.png" (that menu's picture); "grabhand FILE.png" ("Carriage by hand");
    // "clearbed" (the Clear the bed button).
    void play(const QString &what, QString arg)
    {
        // (the page last come to the front, and its terminal if it has one)
        QWidget *shown = byName.contains(front) ? byName[front]->widget() : nullptr;
        TerminalView *t = termOf.value(front);
        if (what == "filament") {      // "filament bay ams1a" (its dialog), "filament dry ams2"
            filamentView->play(arg.section(' ', 0, 0), arg.section(' ', 1));
        } else if (what == "grabmodal") {       // the dialog in front, its picture ("grabmodal FILE.png")
            if (QWidget *d = QApplication::activeModalWidget())
                d->grab().save(arg);
        } else if (what == "closemodal") {
            if (auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                d->reject();
        } else if (what == "baykind") {     // the bay dialog in front: "baykind 0|1|2"
            if (auto *d = dynamic_cast<fil::BayDialog *>(QApplication::activeModalWidget()))
                d->play(QStringLiteral("kind"), arg);
        } else if (what == "page") {
            showPage(arg);
        } else if (what == "layout") {      // "layout screen|watch|debug|custom|named:NAME"; "layout save NAME"
            if (arg.startsWith("save ")) {
                QSettings().setValue("layouts/" + arg.mid(5), saveState(2));
                layout = "named:" + arg.mid(5);
                fillLayouts();
            } else {
                chooseLayout(arg);
            }
        } else if (what == "panel") {       // "panel NAME on|off|float|dock|tab OTHER" (machine, graphs, bed, hands, command, or a page's name)
            const QString name = arg.section(' ', 0, 0), how = arg.section(' ', 1, 1);
            auto named = [this](const QString &name) {
                QDockWidget *d = byName.value(name);
                for (QDockWidget *p : std::as_const(panels))
                    if (p->objectName() == name || (name == "machine" && p == machineDock))
                        d = p;
                return d;
            };
            QDockWidget *d = named(name), *other = named(arg.section(' ', 2, 2));
            if (d && other && how == "tab") {       // (as dropping it on the other's tabs does)
                d->setFloating(false);
                tabifyDockWidget(other, d);
                d->show();
                d->raise();
                changedByHand();
            } else if (d && (how == "float" || how == "dock")) {
                floatView(d, how == "float");
            } else if (d) {
                d->setVisible(how != "off");
            }
        } else if (what == "chips") {       // "chips show [NAME]", "chips reset|power-cycle|boot NAME", "chips use NAME STAMP" (chips.h; no question asked)
            const QString op = arg.section(' ', 0, 0), chipName = arg.section(' ', 1, 1);
            if (op == "show")
                showChip(chipName);
            else
                chipsView->command(op, chipName, arg.section(' ', 2, 2));
        } else if (what == "debug") {       // "debug NAME [wait] [FILE.png]": the debugger dialog of a chip, put on (chipdebug.h); its picture
            ChipDebugDialog *d = ChipDebugDialog::open(id, arg.section(' ', 0, 0), !banner->current().isEmpty(), this);
            const QString shot = arg.section(' ', -1);
            if (arg.section(' ', 1, 1) != "show")
                QTimer::singleShot(1500, d, [d, arg] { d->press(arg.section(' ', 1, 1) == "wait"); });
            if (shot.endsWith(".png"))
                QTimer::singleShot(5000, d, [d, shot] { d->grab().save(shot); });
        } else if (what == "clearbed") {    // "clearbed": the machine panel's Clear the bed, as if clicked
            for (QPushButton *b : machineDock->findChildren<QPushButton *>())
                if (b->text() == tr("Clear the bed"))
                    b->click();
        } else if (what == "crash") {       // "crash details|smaller": the banner's Details or Smaller, as if clicked
            banner->setOpen(arg == "details");
            if (arg == "smaller")
                for (QPushButton *b : banner->findChildren<QPushButton *>())
                    if (b->text() == tr("Smaller"))
                        b->click();
        } else if (what == "flashdialog") {  // "flashdialog FILE.png": the Flash again dialog of the banner's record, its picture, closed
            auto *d = new FlashAgainDialog(id, banner->current().isEmpty() ? crashFixture()["chip_crash"].toObject() : banner->current(), this, !crashFixture().contains("history"));
            d->setAttribute(Qt::WA_DeleteOnClose);
            if (crashFixture().contains("history"))
                d->fake(crashFixture()["history"].toArray(), crashFixture()["boot"].toBool(true));
            d->show();
            QTimer::singleShot(3000, d, [d, arg] {
                d->grab().save(arg);
                d->close();
            });
        } else if (what == "flashagain") {  // "flashagain STAMP|- [FILE.png]": the banner's Flash again, the entry chosen and Flash pressed
            auto *d = new FlashAgainDialog(id, banner->current(), this);
            d->setAttribute(Qt::WA_DeleteOnClose);
            connect(d, &QDialog::accepted, this, [this, d] {
                offerRestartKlipper(tr("%1 Klipper still reports the chip as lost until you restart Klipper.").arg(d->said));
                poll();
            });
            d->show();
            const QString stamp = arg.section(' ', 0, 0), shot = arg.section(' ', 1);
            QTimer::singleShot(2500, d, [d, stamp, shot] {
                if (!shot.isEmpty())
                    d->grab().save(shot);
                d->press(stamp == "-" ? QString() : stamp);
            });
        } else if (what == "report") {      // "report open", "report select NAME", "report grab FILE.png" (report.h)
            ReportDialog *d = ReportDialog::showFor(id, title, this, [this](const QString &said, const QString &file) { saved(said, file); });
            if (arg != "open")
                d->play(arg.section(' ', 0, 0), arg.section(' ', 1));
        } else if (what == "mark") {        // "mark WORDS": something happened now, on the graphs
            graphs->mark(arg);
        } else if (what == "keep") {        // what the window keeps with the printer, written now
            keepLayout();
        } else if (what == "zoom") {        // "zoom 0|1|1.5 ..." (the screen's scale)
            setZoom(arg.toDouble());
        } else if (what == "mount") {       // "mount TURN": View > Screen mounted, that turn
            for (QAction *a : mountTurns->actions())
                if (a->data().toInt() == arg.toInt())
                    a->trigger();
        } else if (what == "mountmenu") {   // "mountmenu FILE.png": that menu, open, as a picture
            mountMenu->popup(mapToGlobal(QPoint(40, 40)));
            QApplication::processEvents();
            mountMenu->grab().save(arg);
            mountMenu->hide();
        } else if (what == "bedshape") {    // "bedshape WORDS" (as the Bed panel sends them)
            control(arg, true);
        } else if (what == "sizes") {       // the least each view asks for, on the standard output (what keeps a window from being made smaller)
            QList<QDockWidget *> every = centre;
            every << panels;
            for (QDockWidget *d : std::as_const(every))
                if (d->widget())
                    printf("%-22s %s %s least %dx%d has %dx%d\n", qPrintable(d->objectName()), d->isVisible() ? "shown " : "hidden", d->isFloating() ? "floating" : "docked  ", d->widget()->minimumSizeHint().width(),
                           d->widget()->minimumSizeHint().height(), d->widget()->width(), d->widget()->height());
            printf("window least %dx%d has %dx%d\n", minimumSizeHint().width(), minimumSizeHint().height(), width(), height());
            fflush(stdout);
        } else if (what == "bedsaid") {     // "bedsaid JSON": the Bed panel given this as the machine's bed_shape (a picture without the machine)
            bedFake = QJsonDocument::fromJson(arg.toUtf8()).object();
            bedPanel->setEnabled(true);
            bedPanel->sync(bedFake);
        } else if (what == "sound" && soundButton) {
            // the speaker button: "sound click", "sound volume N", "sound say" (what it is at, on the standard output)
            soundButton->play(arg);
        } else if (what == "recordvib") {   // "recordvib": Job > Record vibrations, as if chosen
            recordAct->trigger();
        } else if (what == "capture" && arg.startsWith("show")) {
            capDock->show();
            capDock->raise();
        } else if (capPane->play(what, arg)) {
            // (the Logic analyzer pane's: capture record|stop|open DIR|range FROM TO|find TEXT|click X Y|grab FILE)
        } else if (vibPane->play(what, arg)) {
            // (the Vibration pane's: vib record|stop|span SECONDS|summary FILE|live)
        } else if (what == "shaperab") {    // "shaperab open", "shaperab WHAT ARG" (the A/B dialog: ShaperAbDialog::play)
            ShaperAbDialog *d = ShaperAbDialog::open(id, openPrinter);
            if (arg != "open")
                d->play(arg.section(' ', 0, 0), arg.section(' ', 1));
        } else if (faultsPanel && faultsPanel->play(what, arg)) {
            // (faults.h: faultdialog PART KIND FILE.png, faultplan FILE.png)
        } else if (plasticView && plasticView->play(what, arg)) {
        } else if (tweaksPage && tweaksPage->play(what, arg)) {
            // (the Tweaks page's own words: tweak ID VALUE, prepare ID, restart, advanced on|off)
        } else if (attachSection && attachSection->play(what, arg)) {
        } else if (usbPage && usbPage->play(what, arg)) {
            // (the USB page's own words: usbplug PATH, usbro on|off, usbnew SIZE, usbunplug SLOT)
        } else if (filesPage && filesPage->play(what, arg)) {
            // (the Files page's own words: remote, local, select, upload, download, drop, fill, press, ...)
        } else if (what == "attach" || what == "detach") {
            // the serial page in front: Attach / Detach
            if (auto *sp = dynamic_cast<SerialPage *>(shown))
                what == "attach" ? sp->attach() : sp->detach();
        } else if (what == "closewindow") {
            close();
        } else if (what == "showwindow") {
            show();
        } else if (adbPage && what == "connect") {
            adbPage->connectNow();
        } else if (adbPage && what == "disconnect") {
            adbPage->disconnect();
        } else if (adbPage && what == "newtab") {
            addShellTab();
        } else if (adbPage && what == "newshell") {
            adbPage->newShell();
        } else if (what == "knob" && knobPanel) {
            // the knob, by the window's own ways in: "right" / "left" / "press" (its three buttons), "click"
            // (a click on the dial), "wheel N" (the wheel over the dial, N notches up), "drag DEGREES" (the dial
            // dragged round), "key Right|Left|Up|Down|Enter" (the keyboard with the screen in focus),
            // "lcdwheel N" and "lcdclick" (the wheel and a click on the LCD's picture)
            const QString how = arg.section(' ', 0, 0), n = arg.section(' ', 1, 1);
            auto *dial = knobPanel->dial;
            const QPointF mid(dial->width() / 2.0, dial->height() / 2.0);
            auto mouse = [](QWidget *w, QEvent::Type t, QPointF at, Qt::MouseButtons held) {
                QMouseEvent e(t, at, w->mapToGlobal(at), Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(w, &e);
            };
            auto wheel = [](QWidget *w, int notches) {
                QPointF at(w->width() / 2.0, w->height() / 2.0);
                QWheelEvent e(at, w->mapToGlobal(at), QPoint(), QPoint(0, notches * 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QApplication::sendEvent(w, &e);
            };
            if (how == "right")
                knobPanel->right->click();
            else if (how == "left")
                knobPanel->left->click();
            else if (how == "press" || how == "click") {        // a click in the knob's middle
                mouse(dial, QEvent::MouseButtonPress, mid, Qt::LeftButton);
                mouse(dial, QEvent::MouseButtonRelease, mid, Qt::NoButton);
            } else if (how == "wheel")
                wheel(dial, n.toInt());
            else if (how == "lcdwheel")
                wheel(screen, n.toInt());
            else if (how == "lcdclick")
                tap(0.5, 0.5);
            else if (how == "drag") {
                const double r = dial->width() * 0.3;
                auto at = [&](double deg) { return mid + QPointF(qSin(qDegreesToRadians(deg)), -qCos(qDegreesToRadians(deg))) * r; };
                mouse(dial, QEvent::MouseButtonPress, at(0), Qt::LeftButton);
                for (int k = 1; k <= 8; k++)
                    mouse(dial, QEvent::MouseMove, at(n.toDouble() * k / 8), Qt::LeftButton);
                mouse(dial, QEvent::MouseButtonRelease, at(n.toDouble()), Qt::NoButton);
            } else if (how == "key") {
                const int key = n == "Right" ? Qt::Key_Right : n == "Left" ? Qt::Key_Left : n == "Up" ? Qt::Key_Up : n == "Down" ? Qt::Key_Down : Qt::Key_Return;
                // (to whoever has the keyboard, as a key pressed would go: the screen after a click on it
                // or with the mouse over it)
                // (this window's own focus: it holds also while another program's window is the active one)
                QPointer<QWidget> to = focusWidget();
                if (to) {
                    QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
                    QApplication::sendEvent(to, &down);
                    QTimer::singleShot(150, this, [to, key] {
                        QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier);
                        if (to)
                            QApplication::sendEvent(to, &up);
                    });
                }
            } else if (how == "hover") {        // "hover lcd|dial|out": the mouse comes over one of them, or leaves both
                const QPointF at(4, 4);
                QEnterEvent in(at, at, at);
                QEvent out(QEvent::Leave);
                if (n == "lcd")
                    QApplication::sendEvent(screen, &in);
                else if (n == "dial")
                    QApplication::sendEvent(knobPanel, &in);
                else {
                    QApplication::sendEvent(screen, &out);
                    QApplication::sendEvent(knobPanel, &out);
                }
            } else if (how == "shot") {         // "shot FILE": the small screen's own picture
                screen->image().save(n);
            } else if (how == "who") {          // who has the keyboard now, on stderr
                QWidget *f = focusWidget();
                fprintf(stderr, "keys go to: %s%s\n", f ? f->metaObject()->className() : "nobody", f == screen ? " (the screen)" : "");
            }
        } else if (what == "touch") {
            // the touch screen, by the window's own mouse events (the SV08's HDMI screen: above the LCD
            // with screen=both, else the printer's screen): "tap X Y", "drag X1 Y1 X2 Y2 [MS]" (X, Y from 0
            // to 1 across its picture), "shot FILE" (its own picture)
            ScreenView *v = touchView ? touchView : screen;
            const QStringList n = arg.split(' ', Qt::SkipEmptyParts);
            QPointer<ScreenView> to = v;
            auto mouse = [to](QEvent::Type t, QPointF at, Qt::MouseButtons held) {
                if (!to)
                    return;
                QMouseEvent e(t, at, to->mapToGlobal(at), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
                QApplication::sendEvent(to, &e);
            };
            if (n.value(0) == "tap" && n.size() >= 3) {
                const QPointF at = v->pictureAt(n[1].toDouble(), n[2].toDouble());
                mouse(QEvent::MouseButtonPress, at, Qt::LeftButton);
                QTimer::singleShot(150, v, [mouse, at] { mouse(QEvent::MouseButtonRelease, at, Qt::NoButton); });
            } else if (n.value(0) == "drag" && n.size() >= 5) {
                const QPointF a = v->pictureAt(n[1].toDouble(), n[2].toDouble()), b = v->pictureAt(n[3].toDouble(), n[4].toDouble());
                const int ms = n.value(5, "600").toInt(), steps = 12;
                mouse(QEvent::MouseButtonPress, a, Qt::LeftButton);
                for (int k = 1; k <= steps; k++)
                    QTimer::singleShot(ms * k / steps, v, [mouse, a, b, k] { mouse(QEvent::MouseMove, a + (b - a) * k / steps, Qt::LeftButton); });
                QTimer::singleShot(ms + 100, v, [mouse, b] { mouse(QEvent::MouseButtonRelease, b, Qt::NoButton); });
            } else if (n.value(0) == "shot" && n.size() >= 2) {
                v->image().save(n[1]);
            }
        } else if (what == "grab") {
            grab().save(arg);
        } else if (what == "grabhand" && handPad) {     // "Carriage by hand" alone (handpad.h)
            handPad->grab().save(arg);
        } else if (t && what == "type") {
            arg.replace("\\r", "\r").replace("\\e", QString(QChar(0x1b)));
            for (int at = arg.indexOf("\\c"); at >= 0 && at + 2 < arg.size(); at = arg.indexOf("\\c", at + 1))
                arg.replace(at, 3, QChar(arg[at + 2].unicode() & 0x1f));
            t->type(arg);
        } else if (t && what == "size") {
            t->tellSize();
        } else if (t && what == "scroll") {
            t->scrollBy(arg.toInt());
        }
    }

    void powerOff(bool ask)
    {
        if (ask && running && !sureToCut(this, windowTitle(), title, jobState, false))
            return;
        QByteArray i = id.toUtf8();
        auto done = changed;
        // not tied to this window: it may be closing
        async(qApp, [i] { return take(nvm_stop_json(i.constData())); }, [done](const QJsonObject &) { if (done) done(); });
    }

private:
    void poll()
    {
        // (a comparison of input shapers running, its dialog perhaps closed: said, a click brings it back)
        if (abLabel) {
            abLabel->setText(ShaperAbDialog::line());
            abLabel->setVisible(!ShaperAbDialog::line().isEmpty());
        }
        if (busy || deleted)
            return;
        busy = true;
        QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_status_json(i.constData())); }, [this](const QJsonObject &s) {
            busy = false;
            if (s["ok"].toBool())
                display(s);
            else if (s["error"].toString().startsWith(QStringLiteral("no such printer")))
                gone();
        });
    }

    // The job: asked of the printer over its network, as Creality Print would.
    void buildJobMenu()
    {
        job = menuBar()->addMenu(tr("&Job"));
        connect(job->addAction(themed("document-open", QStyle::SP_DialogOpenButton), tr("&Print a G-code file…")), &QAction::triggered, this, [this] {
            QSettings s;
            QString f = QFileDialog::getOpenFileName(this, tr("Print a G-code file"), s.value("gcode-dir").toString(), tr("G-code (*.gcode *.g);;All files (*)"));
            if (f.isEmpty())
                return;
            s.setValue("gcode-dir", QFileInfo(f).absolutePath());
            statusBar()->showMessage(tr("Sending %1 to the printer…").arg(QFileInfo(f).fileName()));
            lan("send", f, true);
        });
        job->addSeparator();
        connect(job->addAction(tr("P&ause the print")), &QAction::triggered, this, [this] { lan("pause", QString(), true); });
        connect(job->addAction(tr("&Resume the print")), &QAction::triggered, this, [this] { lan("resume", QString(), true); });
        connect(job->addAction(tr("&Stop the print")), &QAction::triggered, this, [this] {
            if (!sure(this, windowTitle(), tr("Stop the print?"), tr("It cannot be resumed."), tr("Stop the print")))
                return;
            // said at once and until the printer says the print has ended: it finishes its move (a homing,
            // a probing) first, which can take a minute
            stopping = true;
            stoppingSince.start();
            jobLabel->setText(tr("Stopping the print…"));
            lan("stop", QString(), true);
        });
        job->addSeparator();
        connect(job->addAction(tr("Heat the &nozzle…")), &QAction::triggered, this, [this] {
            bool ok = false;
            int v = QInputDialog::getInt(this, windowTitle(), tr("Nozzle temperature in °C (0: off)"), 200, 0, 300, 5, &ok);
            if (ok)
                lan("nozzle", QString::number(v), true);
        });
        connect(job->addAction(tr("Heat the &bed…")), &QAction::triggered, this, [this] {
            bool ok = false;
            int v = QInputDialog::getInt(this, windowTitle(), tr("Bed temperature in °C (0: off)"), 60, 0, 120, 5, &ok);
            if (ok)
                lan("bed", QString::number(v), true);
        });
        connect(job->addAction(tr("Run a &G-code command…")), &QAction::triggered, this, [this] {
            bool ok = false;
            QString c = QInputDialog::getText(this, windowTitle(), tr("G-code command, as typed into a console (G28, M106 S255, BED_MESH_CALIBRATE …)"), QLineEdit::Normal, lastGcode, &ok).trimmed();
            if (ok && !c.isEmpty()) {
                lastGcode = c;
                lan("gcode", c, true);
            }
        });
        job->addSeparator();
        // the vibration recorder (vibration.h): its pane is where it is stopped and seen
        recordAct = job->addAction(tr("Record &vibrations"));
        recordAct->setCheckable(true);
        recordAct->setToolTip(tr("Records the head's motion for every millisecond of printer time, and the accelerometer readings, to a file; live graphs in the Vibration pane"));
        connect(recordAct, &QAction::triggered, this, [this](bool on) {
            showVibration();
            vibPane->record(on);
        });
        // copies of a golden printer, calibrated three ways, the same moves recorded (shaperab.h)
        auto *ab = job->addAction(tr("&Compare input shapers (A/B)…"));
        ab->setToolTip(tr("Compares no shaping with Klipper's calibration (and your own) on copies of a golden printer: how much the head rings after each move"));
        connect(ab, &QAction::triggered, this, [this] { ShaperAbDialog::open(id, openPrinter); });
        job->addSeparator();
        jobNote = job->addAction(QString());
        jobNote->setEnabled(false);
    }

    // the job line while no job service answers on the printer's network
    QString waitingWords() const
    {
        return netPort ? tr("Waiting for Moonraker (port %1) or Creality's service (port %2) to answer").arg(netPort + 3).arg(netPort + 1)
                       : tr("Waiting for the printer's network");
    }

    void lan(const QString &action, const QString &arg, bool loud)
    {
        jobBusy = true;
        QByteArray i = id.toUtf8(), a = action.toUtf8(), g = arg.toUtf8();
        async(this, [i, a, g] { return take(nvm_lan_json(i.constData(), a.constData(), g.constData())); }, [this, loud](const QJsonObject &r) {
            jobBusy = false;
            if (u1Hands)        // (what the firmware waits for a hand to do, where it says so)
                u1Hands->asked(r["asks"].toObject());
            if (handPad)
                handPad->asked(r["asks"].toObject());
            if (loud)
                statusBar()->clearMessage();
            if (!r["ok"].toBool()) {
                jobState.clear();
                jobObj = QJsonObject();
                if (loud)
                    complain(this, r);
                else if (jobService == "moonraker")     // (Moonraker answers; Klipper behind it is not ready: starting, or in error)
                    jobLabel->setText(tr("Moonraker is up, Klipper not ready yet (%1)").arg(klippyState.isEmpty() ? tr("starting") : klippyState));
                else
                    jobLabel->setText(waitingWords());
                return;
            }
            const QJsonObject j = r["job"].toObject();
            QString st = j["state"].toString();
            static const QHash<QString, QString> names = {{"idle", tr("No job")}, {"printing", tr("Printing")}, {"finished", tr("Finished")},
                                                          {"failed", tr("Failed")}, {"stopped", tr("Stopped")}, {"paused", tr("Paused")}};
            // on the graphs: a print's start and end, a heater's new target
            if (st != jobState && (st == "printing" || jobState == "printing") && !jobState.isEmpty())
                graphs->mark(st == "printing" ? tr("Print start") : st == "paused" ? tr("Print paused") : tr("Print end"));
            const int targets[2] = {int(j["nozzle_target"].toDouble() + 0.5), int(j["bed_target"].toDouble() + 0.5)};
            if (!jobObj.isEmpty()) {
                if (targets[0] != int(jobObj["nozzle_target"].toDouble() + 0.5))
                    graphs->mark(targets[0] ? tr("Nozzle to %1 °C").arg(targets[0]) : tr("Nozzle heater off"));
                if (targets[1] != int(jobObj["bed_target"].toDouble() + 0.5))
                    graphs->mark(targets[1] ? tr("Bed to %1 °C").arg(targets[1]) : tr("Bed heater off"));
            }
            jobObj = j;
            jobState = st;
            // "Stop the print" was chosen: until the printer says the print ended (or five minutes passed)
            if (stopping && ((st != "printing" && st != "paused") || stoppingSince.elapsed() > 300000))
                stopping = false;
            QString text = stopping ? tr("Stopping the print:") : names.value(st, tr("Job unknown"));
            if (st != "idle" && !j["file"].toString().isEmpty()) {
                text += tr(" %1, %2 %").arg(j["file"].toString()).arg(j["progress"].toDouble(), 0, 'f', 0);
                if (j["layers"].toDouble() > 0)
                    text += tr(", layer %1 of %2").arg(j["layer"].toDouble(), 0, 'f', 0).arg(j["layers"].toDouble(), 0, 'f', 0);
                if (st == "printing" && !stopping && j["seconds_left"].toDouble() > 0)
                    text += tr(", %1 min left").arg(j["seconds_left"].toDouble() / 60, 0, 'f', 0);
            }
            if (!j["message"].toString().isEmpty() && st == "failed")
                text += tr("  (%1)").arg(j["message"].toString());
            else if (j["error"].toInt())
                text += tr("  (error %1)").arg(j["error"].toInt());
            // which service it came through, quietly after it
            const QString via = r["via"].toString() == "moonraker" ? tr("via Moonraker") : r["via"].toString() == "creality" ? tr("via Creality's service") : QString();
            if (st == "idle" && !stopping)      // (no job: the state beside the name says "ready")
                jobLabel->setText(QString());
            else
                jobLabel->setText(via.isEmpty() ? text : QStringLiteral("%1 · %2").arg(text, via));
            if (loud && r.contains("answers")) {
                QStringList lines;
                for (const auto &v : r["answers"].toArray())
                    lines << (v.isString() ? v.toString() : QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact)));
                statusBar()->showMessage(lines.isEmpty() ? tr("Sent.") : lines.join("  "), 8000);
            }
        });
    }

    // one thing that can be done by hand, in the menu and in the panel
    QAction *hand(const QString &label, const QString &wordsOn, const QString &wordsOff)
    {
        auto *a = hands->addAction(label);
        a->setCheckable(true);
        auto *box = new QCheckBox(label);
        handsLayout->addWidget(box);
        connect(box, &QCheckBox::clicked, a, &QAction::trigger);
        connect(a, &QAction::toggled, box, &QCheckBox::setChecked);
        connect(a, &QAction::triggered, this, [this, wordsOn, wordsOff](bool on) { control(on ? wordsOn : wordsOff); });
        return a;
    }

    void control(const QString &words, bool bed = false)
    {
        if (words.startsWith("cfs") && words.size() > 5 && words[5] == '=') {
            // which slots were run empty rather than taken out: the box itself only knows "no spool"
            const int slot = (words[3].digitValue() - 1) * 4 + (words[4].toLatin1() - 'a');
            if (words.endsWith("=empty"))
                emptied.insert(slot);
            else if (words.endsWith("=in") || words.endsWith("=out"))
                emptied.remove(slot);
        }
        QByteArray i = id.toUtf8(), w = words.toUtf8();
        async(this, [i, w] { return take(nvm_control_json(i.constData(), w.constData())); }, [this, bed](const QJsonObject &r) {
            if (!r["ok"].toBool())
                statusBar()->showMessage(r["error"].toString(), 5000);
            if (bed)        // (the Bed view says a refusal whole, where the sliders are)
                bedPanel->answered(r["ok"].toBool() ? QString() : r["error"].toString());
            poll();
        });
    }

    void heading(const QString &text)
    {
        hands->addSection(text);
        auto *l = new QLabel(text);
        QFont f = l->font();
        f.setBold(true);
        l->setFont(f);
        l->setContentsMargins(0, handsLayout->count() ? 8 : 0, 0, 0);
        handsLayout->addWidget(l);
    }

    // builds the panel for this printer's parts (once, when the machine is first seen)
    void buildHands(const QJsonObject &p)
    {
        const QJsonArray filament = p["filament"].toArray();
        if (p["docks"].isObject()) {    // tool heads that each have a dock (the Snapmaker U1): u1hands.h
            heading(tr("Tool heads and build plate"));
            u1Hands = new U1Hands(int(p["docks"].toObject()["at"].toArray().size()), [this](const QString &words) { control(words); }, hands);
            handsLayout->addWidget(u1Hands);
        }
        if (p["hand"].isObject()) {     // a hand on the carriage (the Creator 5's holder calibration): handpad.h
            heading(tr("Carriage by hand"));
            handPad = new HandPad(int(p["holders"].toArray().size()), [this](const QString &words) { control(words); });
            handsLayout->addWidget(handPad);
        }
        if (p["doors"].isObject()) {    // door switches (the Creator 5 Pro's front door and top lid)
            const QJsonObject d = p["doors"].toObject();
            heading(tr("Doors"));
            if (!d["door_open"].isNull())
                doorAct = hand(tr("Front door open"), "door=open", "door=closed");
            if (!d["lid_open"].isNull())
                lidAct = hand(tr("Top lid open"), "lid=open", "lid=closed");
        }
        for (qsizetype i = 0; i < filament.size(); i++) {
            if (i == 0)
                heading(tr("Filament"));
            QString n = filament.size() > 1 ? tr("Filament removed at switch %1").arg(i + 1) : tr("Filament removed");
            filamentActs << hand(n, QStringLiteral("filament%1=out").arg(i), QStringLiteral("filament%1=in").arg(i));
        }
        buildBoxes();
        buildUnit();
        // (fans held still, thermistors and heaters: in Faults, faults.h)

        auto *note = new QLabel(tr("Things you could do to a real printer. The firmware notices the same way it would there: through its sensors."));
        note->setWordWrap(true);
        note->setEnabled(false);
        note->setContentsMargins(0, 10, 0, 0);
        handsLayout->addWidget(note);
        handsLayout->addStretch(1);
        built = true;
    }

    // The filament boxes (CFS) of a printer fitted with them: for each slot, what one can do to its spool.
    void buildBoxes()
    {
        const QJsonArray list = boxes["boxes"].toArray();
        for (qsizetype b = 0; b < list.size(); b++) {
            heading(list.size() > 1 ? tr("Filament box %1").arg(b + 1) : tr("Filament box"));
            auto *g = new QGridLayout;
            const QString columns[] = {tr("Slot"), tr("Removed"), tr("Run empty"), tr("Stuck"), tr("Blocked")};
            for (int c = 0; c < 5; c++)
                g->addWidget(new QLabel(columns[c]), 0, c);
            auto check = [this](const QString &on, const QString &off) {
                auto *box = new QCheckBox;
                connect(box, &QCheckBox::clicked, this, [this, on, off](bool yes) { control(yes ? on : off); });
                boxChecks << box;
                return box;
            };
            for (int k = 0; k < 4; k++) {
                const QString slot = QStringLiteral("cfs%1%2").arg(b + 1).arg(QChar('a' + k));
                g->addWidget(new QLabel(QString(QChar('A' + k))), k + 1, 0);
                g->addWidget(check(slot + "=out", slot + "=in"), k + 1, 1);
                g->addWidget(check(slot + "=empty", slot + "=in"), k + 1, 2);
                // stuck in the box, and blocked beyond it (a finger at the head's filament sensor, a blocked hot end):
                // "=ok" frees the slot of both, so the other is put back while it stays ticked
                auto *stuck = new QCheckBox, *blocked = new QCheckBox;
                boxChecks << stuck << blocked;
                auto freed = [this, slot](QCheckBox *other, const QString &again) {
                    control(slot + "=ok" + (other->isChecked() ? " " + slot + again : QString()));
                };
                connect(stuck, &QCheckBox::clicked, this, [this, slot, freed, blocked](bool yes) {
                    if (yes)
                        control(slot + "=jam");
                    else
                        freed(blocked, "=clog");
                });
                connect(blocked, &QCheckBox::clicked, this, [this, slot, freed, stuck](bool yes) {
                    if (yes)
                        control(slot + "=clog");
                    else
                        freed(stuck, "=jam");
                });
                blocked->setToolTip(tr("Blocked past the box: the filament stops just after the printer's filament sensor, "
                                       "as if a finger held it there or the hot end were clogged"));
                g->addWidget(stuck, k + 1, 3);
                g->addWidget(blocked, k + 1, 4);
            }
            g->setColumnStretch(5, 1);
            handsLayout->addLayout(g);
            auto *cable = check(QStringLiteral("cfs%1=off").arg(b + 1), QStringLiteral("cfs%1=on").arg(b + 1));
            cable->setText(tr("Cable unplugged"));
            handsLayout->addWidget(cable);
        }
    }

    // ... and what the boxes say of themselves, into those boxes
    void syncBoxes()
    {
        const QJsonArray list = boxes["boxes"].toArray();
        for (qsizetype b = 0; b < list.size() && (b + 1) * 17 <= boxChecks.size(); b++) {
            const QJsonObject box = list[b].toObject();
            const QJsonArray spools = box["slots"].toArray();
            for (int k = 0; k < 4 && k < spools.size(); k++) {
                const QJsonObject slot = spools[k].toObject();
                const bool spool = slot["spool"].toBool(), empty = !spool && slot["left"].toInt() == 0 && emptied.contains(b * 4 + k);
                boxChecks[b * 17 + k * 4]->setChecked(!spool && !empty);
                boxChecks[b * 17 + k * 4 + 1]->setChecked(empty);
                boxChecks[b * 17 + k * 4 + 2]->setChecked(slot["jam"].toBool());
                boxChecks[b * 17 + k * 4 + 3]->setChecked(slot["clog"].toBool());
            }
            boxChecks[b * 17 + 16]->setChecked(!box["connected"].toBool());
        }
    }

    // The filament feed unit (CFS nano) of a printer that has one: for each inlet, what one can do to its filament.
    void buildUnit()
    {
        if (unit.isEmpty())
            return;
        heading(tr("Filament feed unit"));
        auto *g = new QGridLayout;
        const QString columns[] = {tr("Inlet"), tr("Pulled out"), tr("Run empty"), tr("Stuck"), tr("Tag not read")};
        const bool reader = !tags.isEmpty();    // the board that reads the spools' tags
        for (int c = 0; c < (reader ? 5 : 4); c++)
            g->addWidget(new QLabel(columns[c]), 0, c);
        auto check = [this](const QString &on, const QString &off) {
            auto *box = new QCheckBox;
            connect(box, &QCheckBox::clicked, this, [this, on, off](bool yes) {
                if (on.startsWith("nano_") && (on.endsWith("=empty") || on.endsWith("=out"))) {
                    const int inlet = on[5].toLatin1() - 'a';
                    if (yes && on.endsWith("=empty"))
                        unitEmptied.insert(inlet);
                    else
                        unitEmptied.remove(inlet);
                }
                control(yes ? on : off);
            });
            unitChecks << box;
            return box;
        };
        for (int k = 0; k < 4; k++) {
            const QString inlet = QStringLiteral("nano_%1").arg(QChar('a' + k));
            g->addWidget(new QLabel(QString(QChar('A' + k))), k + 1, 0);
            g->addWidget(check(inlet + "=out", inlet + "=in"), k + 1, 1);
            g->addWidget(check(inlet + "=empty", inlet + "=in"), k + 1, 2);
            g->addWidget(check(inlet + "=jam", inlet + "=ok"), k + 1, 3);
        }
        for (int k = 0; k < 4 && reader; k++) {
            // a spool without a tag (or turned so that it is not read) in place of the one the settings give
            const QString spool = QStringLiteral("tag_%1").arg(QChar('a' + k));
            auto *box = new QCheckBox;
            connect(box, &QCheckBox::clicked, this, [this, spool](bool yes) { control(spool + (yes ? "=off" : "=on")); });
            tagChecks << box;
            g->addWidget(box, k + 1, 4);
        }
        g->setColumnStretch(5, 1);
        handsLayout->addLayout(g);
        auto *cable = check(QStringLiteral("nano=off"), QStringLiteral("nano=on"));
        cable->setText(tr("Cable unplugged"));
        handsLayout->addWidget(cable);
    }

    void syncUnit()
    {
        const QJsonArray inlets = unit["slots"].toArray();
        if (unitChecks.size() < 13)
            return;
        for (int k = 0; k < 4 && k < inlets.size(); k++) {
            const QJsonObject inlet = inlets[k].toObject();
            const bool spool = inlet["spool"].toBool(), empty = !spool && unitEmptied.contains(k);
            unitChecks[k * 3]->setChecked(!spool && !empty);
            unitChecks[k * 3 + 1]->setChecked(empty);
            unitChecks[k * 3 + 2]->setChecked(inlet["jam"].toBool());
        }
        unitChecks[12]->setChecked(!unit["connected"].toBool());
        const QJsonArray spools = tags["tags"].toArray();
        for (int k = 0; k < tagChecks.size() && k < spools.size(); k++) {
            const QJsonObject spool = spools[k].toObject();
            tagChecks[k]->setChecked(!spool["read"].toBool());
            tagChecks[k]->setEnabled(!spool["tag"].toString().isEmpty());   // nothing to put back where the settings give no tag
        }
    }

    // View > Screen mounted: the turns, as built first, a tick at the one chosen
    void showMount(const QJsonObject &s)
    {
        mountMenu->menuAction()->setVisible(mount::has(s));
        if (!mount::has(s))
            return;
        mountStatus = s;
        QStringList labels;
        for (const mount::Choice &c : mount::choices(s))
            labels << c.label;
        if (labels != mountLabels) {
            mountMenu->clear();         // (its actions go, and with them out of the group)
            for (const mount::Choice &c : mount::choices(s)) {
                QAction *a = mountMenu->addAction(c.label);
                a->setCheckable(true);
                a->setData(c.turn);
                if (!mount::name(s, c.turn).isEmpty())
                    a->setToolTip(tr("A real mounting of this printer's screen: not counted as a difference from the real printer"));
                mountTurns->addAction(a);
                const int turn = c.turn;
                connect(a, &QAction::triggered, this, [this, turn] { setMount(turn); });
            }
            mountLabels = labels;
        }
        const int turn = mount::chosen(s);
        for (QAction *a : mountTurns->actions())
            a->setChecked(a->data().toInt() == turn);
    }
    // ... one chosen: kept, and a running printer's window turns at once (the emulator's "rotate")
    void setMount(int turn)
    {
        if (turn == mount::chosen(mountStatus))
            return;
        const QByteArray i = id.toUtf8(), v = QJsonDocument(mount::setting(mountStatus, turn)).toJson(QJsonDocument::Compact);
        const QString label = mount::label(mountStatus, turn);
        const bool live = running;
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this, label, live](const QJsonObject &r) {
            complain(this, r);
            if (r["ok"].toBool())
                statusBar()->showMessage(live ? tr("Screen mounted: %1, rotated now").arg(label) : tr("Screen mounted: %1, from the next start").arg(label), 8000);
            poll();
            if (changed)
                changed();
        });
    }

    // The printer was deleted while its window was open (a recipe's or a test's printer, or by hand): nothing runs any more,
    // so the window says so instead of keeping the last state it was told
    void gone()
    {
        if (deleted)
            return;
        deleted = true;
        running = false;
        for (auto *t : terminals)
            t->setRunning(false);
        if (soundButton)
            soundButton->follow(QJsonObject(), false);
        setWindowTitle(tr("scribbler - %1 - deleted").arg(title.isEmpty() ? id : title));
        statusBar()->showMessage(tr("This printer was deleted and is no longer running. Close this window."));
    }

    void display(const QJsonObject &status)
    {
        statusShown = status;
        QJsonObject s = withFixture(status);
        // an alert dismissed here a moment ago: quiet at once, before the core's next status says so (dismissCrash)
        if (crashDismissed.contains(shell::crashAlertKey(shell::crashAlert(s)))) {
            QJsonValue next;        // (the next one that alerts, if there is one)
            for (const QJsonValue &v : s["chip_crashes"].toArray())
                if (next.isNull() && v.toObject()["over"].isNull() && !crashDismissed.contains(shell::crashAlertKey(v.toObject())))
                    next = v;
            s["chip_alert"] = next;
        }
        title = s["name"].toString();
        running = s["running"].toBool();
        // the filament units (filament.h): the view, and the layout that shows it, while the printer has them
        {
            const bool has = s["ams"].isObject();
            if (has != hasUnits) {
                hasUnits = has;
                filamentDock->toggleViewAction()->setVisible(has);
                if (!has)
                    filamentDock->hide();
                fillLayouts();
            }
            if (has || filamentDock->isVisible())
                filamentView->sync(s["ams"].toObject(), running);
        }
        for (auto *t : terminals)
            t->setRunning(running);
        // heard while it runs and its window is there (shown or minimized; not after "close, keep it running")
        if (soundButton)
            soundButton->follow(s["settings"].toObject(), running && !isHidden());
        const QJsonObject p = s["printer"].toObject();
        const bool paused = s["paused"].toBool();
        setWindowTitle(tr("scribbler - %1 (%2)%3").arg(title, s["model_name"].toString(), !running ? tr(" - off") : paused ? tr(" - paused") : QString()));
        {   // beside the name: its state, in the words the manager uses (shell.h)
            const shell::Look look = shell::look();
            shell::State st = shell::describe(s, jobObj, startBusy);
            // (a printer without Moonraker - the stock K1 family - says Klipper's state nowhere else: as the faults' watch saw it)
            const QString faultKlippy = s["faults"].toObject()["klippy"].toObject()["state"].toString();
            if (running && st.kind == shell::State::On && s["services"].toObject()["klippy"].isNull() && (faultKlippy == "shutdown" || faultKlippy == "error")) {
                st.kind = shell::State::Wait;
                st.pill = tr("Running · Klipper stopped");
            }
            nameLabel->setText(title);
            const QColor back = shell::pillBack(look, st.kind), text = shell::pillText(look, st.kind);
            const QString css = QStringLiteral("background: %1; color: %2; border-radius: 10px; padding: 3px 10px; font-size: %3px; font-weight: 600;").arg(back.name(), text.name()).arg(look.small());
            if (css != pill->styleSheet())
                pill->setStyleSheet(css);
            pill->setText(st.pill);
        }
        QTimer::singleShot(0, this, [this] { fitTop(); });      // (once the name and its state below are in)
        // a crashed chip, or a chip Klipper shut down: the banner (and the Chips view's and the Klipper tab's words)
        {
            const QJsonObject crash = s["running"].toBool() ? s["chip_crash"].toObject() : QJsonObject();
            const QJsonObject stop = s["running"].toBool() ? s["klipper_stop"].toObject() : QJsonObject();
            // (the banner: the crash that alerts - not one dismissed; the Chips view and the log's notes: the record)
            const bool show = banner->set(s["running"].toBool() ? shell::crashAlert(s) : QJsonObject(), stop);
            if (show != crashBar->isVisible())
                crashBar->setVisible(show);
            crashDir = s["dir"].toString();
            chipsView->setCrashes(s["running"].toBool() ? s["chip_crashes"].toArray() : QJsonArray(), crash);
            if (klipperLog)
                klipperLog->setCrash(!crash.isEmpty() && crash["over"].isNull());
        }
        // faults: the panel, the pill beside the state, the banner
        {
            faultsPanel->sync(s, running);
            faultsMenu->setEnabled(running);
            const int on = running ? faultsPanel->onCount() : 0, armed = running ? faultsPanel->armedCount() : 0;
            const shell::Look look = shell::look();
            faultPill->setVisible(on || armed);
            faultPill->setText(on ? (on == 1 ? tr("1 fault active") : tr("%1 faults active").arg(on)) : (armed == 1 ? tr("1 fault pending") : tr("%1 faults pending").arg(armed)));
            faultPill->setToolTip(tr("See the Faults panel"));
            const QString css = QStringLiteral("background: %1; color: %2; border-radius: 10px; padding: 3px 10px; font-size: %3px; font-weight: 600;")
                                    .arg((on ? look.waitBack : look.picked).name(), (on ? look.waitText : look.link).name()).arg(look.small());
            if (css != faultPill->styleSheet())
                faultPill->setStyleSheet(css);
            const bool show = running && faultBanner->set(s["faults"].toObject());
            if (show != faultBar->isVisible())
                faultBar->setVisible(show);
            // scribbler's lines in Klipper's console: each fault set, fired, ended or cleared, as this window saw it
            QMap<int, QString> now;
            QMap<int, QJsonObject> what;
            for (const char *k : {"waiting", "armed", "on"})
                for (const auto &x : s["faults"].toObject()[k].toArray()) {
                    now[x.toObject()["id"].toInt()] = QString::fromLatin1(k);
                    what[x.toObject()["id"].toInt()] = x.toObject();
                }
            if (klipperLog && faultsSeen) {
                for (auto i = now.cbegin(); i != now.cend(); ++i) {
                    const QJsonObject f = what[i.key()];
                    const QString name = QStringLiteral("#%1 %2").arg(i.key()).arg(f["words"].toString());
                    if (!faultsWere.contains(i.key()))
                        klipperLog->scribblerLine(i.value() == "on" ? tr("fault %1 set, active now (by %2)").arg(name, f["by"].toString())
                                                                     : tr("fault %1 set, triggers at %2 (by %3)").arg(name, f["at"].toString(), f["by"].toString()));
                    else if (faultsWere[i.key()] != "on" && i.value() == "on")
                        klipperLog->scribblerLine(tr("fault %1 triggered").arg(name));
                }
                for (auto i = faultsWere.cbegin(); i != faultsWere.cend(); ++i)
                    if (!now.contains(i.key()))
                        klipperLog->scribblerLine(tr("fault #%1 cleared").arg(i.key()));
            }
            faultsWere = now;
            faultsSeen = true;
        }
        showBootImage(s);
        flashnote::statusLine(s, &flashShown, statusBar());      // a chip flashed: a line for half a minute (flashnote.h)
        // a new run: the graphs begin again
        if (running && s["started"].toDouble() != runStarted) {
            runStarted = s["started"].toDouble();
            graphs->clear();
            plugged = -1;
            jobObj = QJsonObject();
        }
        pauseAct->setEnabled(running);
        pauseAct->setChecked(paused);
        startAct->setVisible(!running);
        restartAct->setEnabled(running);
        restartKlipperAct->setEnabled(running);
        offAct->setEnabled(running);
        screen->setInteractive(running && !paused);
        showKnob(s);
        showMount(s);
        screen->setNote(s["screen_note"].toString());   // (a screen not emulated yet says so)
        const QJsonArray b = s["bed"].toArray();
        if (!sized && b.size() == 3) {
            plan->setBed(b[0].toDouble(), b[1].toDouble(), b[2].toDouble());
            solid->setBed(b[0].toDouble(), b[1].toDouble(), b[2].toDouble());
            bedPanel->setBed(b[0].toDouble(), b[1].toDouble());
            solid->setKind(s["kinematics"].toString() == "corexy");
            solid->setLook(s["model"].toString());      // its look in the 3D view (gui/looks.json)
            sized = true;
        }
        solid->setFitted(s["settings"].toObject());     // a filament box or feed unit, drawn where it goes
        if (plasticView)
            plasticView->setOn(s["settings"].toObject()["plastic"].toString() == "on");     // (the simulated plastic: plastic.h)
        {
            QStringList on, tips;
            for (const auto &v : s["tweaks_on"].toArray()) {
                const QJsonObject t = v.toObject();
                on << (t["value"].toString() == "on" ? t["label"].toString() : tr("%1 %2").arg(t["label"].toString(), t["value"].toString()));
            }
            for (const auto &v : s["first_start"].toObject()["written"].toArray())
                tips << v.toString();
            tweakLabel->setText(on.isEmpty() ? QString() : tr("Tweaks on: <b>%1</b>").arg(on.join(" · ").toHtmlEscaped()));
            tweakLabel->setToolTip(on.isEmpty() ? QString()
                                   : tr("Less faithful than the real printer, or faster (change them in Machine > Settings).") + (tips.isEmpty() ? QString() : "\n" + tips.join("\n")));
            tweakLabel->setVisible(!on.isEmpty());
        }

        // the network: where the printer's own servers are on this computer
        QString net = s["settings"].toObject()["network"].toString("none");
        int port = s["net_port"].toInt();
        netPort = port;
        webUi = s["web_ui"].toString();         // (Mainsail on the SV08, by its model)
        // what really answers on its network while it runs (the core asks every so often: services)
        const QJsonObject svc = s["services"].toObject();
        jobService = running ? svc["job"].toString() : QString();
        klippyState = running ? svc["klippy"].toString() : QString();
        const QJsonArray found = running ? svc["pages"].toArray() : QJsonArray();
        const int adb = s["settings"].toObject()["adb"].toBool() ? s["adb_port"].toInt() : 0;
        // the camera's WebRTC page with the browser live view on (`browser_live_view`, the T113 boards: port 8000)
        const int liveView = s["settings"].toObject()["browser_live_view"].toString() == "on" ? s["net_more"].toObject()["8000"].toInt() : 0;
        QString sig = net + QString::number(port) + (running ? "1" : "0") + QString::number(adb) + QString::number(liveView) + jobService + svc["web"].toString()
                      + QString::number(svc["moonraker_port"].toInt()) + QString::number(svc["creality_port"].toInt())
                      + QString::fromUtf8(QJsonDocument(found).toJson(QJsonDocument::Compact));
        if (sig != networkSig) {
            networkSig = sig;
            network->clear();
            if (net == "none" || !port) {
                network->addAction(tr("This printer has no network (Settings in the launcher)"))->setEnabled(false);
            } else {
                network->addAction(tr("Connected by %1").arg(networkName(net)))->setEnabled(false);
                if ((net == "wifi" || net == "both") && webUi.isEmpty() && jobService.isEmpty())   // the emulated chip finds one network; joining it is the printer's business
                    network->addAction(tr("First join the network \"scribbler-open\" (or \"scribbler\", password scribbler) on the printer's screen"))->setEnabled(false);
                network->addSeparator();
                auto openAt = [this](const QString &label, int at) {
                    const QUrl url(QStringLiteral("http://127.0.0.1:%1/").arg(at));
                    connect(network->addAction(label), &QAction::triggered, this, [url] { QDesktopServices::openUrl(url); });
                };
                static const QHash<QString, QString> names = {{"mainsail", tr("Mainsail")}, {"fluidd", tr("Fluidd")}, {"creality", tr("Creality's web page")}};
                // Mainsail and Fluidd are Moonraker's pages: offered once Moonraker answers (before, they
                // only say "no Moonraker connection" - a slow start, the Creator 5's two minutes)
                const bool moonUp = svc["moonraker_port"].toInt() != 0;
                auto offer = [&](const QString &kind, const QString &label, int at) {
                    if ((kind == "mainsail" || kind == "fluidd") && !moonUp)
                        network->addAction(tr("%1: starting… (available once Moonraker responds)").arg(names.value(kind)))->setEnabled(false);
                    else
                        openAt(label, at);
                };
                // its web pages as found: the one it is used by first (Mainsail, else Fluidd, else Creality's;
                // Fluidd before Mainsail by the launcher's Preferences)
                const int first = svc["web_port"].toInt();
                for (const auto &v : found) {
                    const QJsonObject pg = v.toObject();
                    if (pg["port"].toInt() != first)
                        continue;
                    const QString name = names.value(pg["kind"].toString());
                    offer(pg["kind"].toString(), name.isEmpty() ? tr("Open the printer's web page")
                          : pg["kind"] == "creality" ? tr("Open the printer's web page (Creality's)")
                                                     : tr("Open %1, the printer's web page").arg(name), first);
                }
                QSet<QString> listed = {svc["web"].toString()};     // (Fluidd on both its 80 and 4408: once)
                for (const auto &v : found) {
                    const QJsonObject pg = v.toObject();
                    if (pg["port"].toInt() == first || listed.contains(pg["kind"].toString()))
                        continue;
                    listed.insert(pg["kind"].toString());
                    const QString name = names.value(pg["kind"].toString(), tr("another web page"));
                    offer(pg["kind"].toString(), tr("Open %1 (also on the printer, port %2)").arg(name).arg(pg["guest_port"].toInt()), pg["port"].toInt());
                }
                if (svc["moonraker_port"].toInt())
                    openAt(tr("Open Moonraker, the API that print jobs use"), svc["moonraker_port"].toInt());
                if (liveView && running)
                    openAt(tr("Open the camera's live view (WebRTC, in your browser)"), liveView);
                if (svc["creality_port"].toInt())
                    network->addAction(tr("Creality Print reaches it at 127.0.0.1, port %1").arg(svc["creality_port"].toInt()))->setEnabled(false);
                if (!running)
                    network->addAction(tr("Its web page and services are detected while it runs (at 127.0.0.1, ports from %1)").arg(port))->setEnabled(false);
                else if (found.isEmpty() && jobService.isEmpty())
                    network->addAction(tr("No answer on its network yet: looking for Mainsail, Fluidd, Moonraker and Creality's services"))->setEnabled(false);
            }
            if (adb) {
                // for development: the adb daemon that was put on this printer when it was made
                network->addSeparator();
                network->addAction(tr("adb connect 127.0.0.1:%1 (development)").arg(adb))->setEnabled(false);
            }
        }

        hasNetwork = net != "none" && port;
        if (klipperLog)
            klipperLog->setActive(running && hasNetwork);
        for (QAction *a : job->actions())
            if (a != jobNote)
                a->setEnabled(running && hasNetwork && !jobService.isEmpty());
        jobNote->setText(!hasNetwork ? tr("Needs a network: choose one in the launcher's Settings")
                         : jobService == "moonraker" ? tr("Sent through Moonraker, as Mainsail and Fluidd do")
                         : jobService == "creality" ? tr("Sent through Creality's service, as Creality Print does")
                         : running ? tr("Waiting for Moonraker or Creality's service on the printer's network")
                                   : tr("Sent over the printer's network while it runs"));
        if (!running || !hasNetwork || jobService.isEmpty()) {
            jobState.clear();       // (nothing to ask: whether it prints is not known)
            jobObj = QJsonObject();
            stopping = false;
        }
        if (!running || !hasNetwork)
            jobLabel->setText(QString());
        else if (jobService.isEmpty()) {
            // nothing to ask jobs of yet: what it waits for; its web page where one was found (or is known by
            // its model) - Mainsail's and Fluidd's need Moonraker, which does not answer yet: no link until it does
            const QString web = svc["web"].toString();
            const QString name = web == "mainsail" ? QStringLiteral("Mainsail") : web == "fluidd" ? QStringLiteral("Fluidd") : webUi;
            QString text = waitingWords();
            if (!name.isEmpty())
                text += tr("  -  %1: starting…").arg(name);
            jobLabel->setText(text);
        }
        handsPanel->setEnabled(running && !p.isEmpty());
        hands->setEnabled(running && !p.isEmpty());
        bedPanel->setEnabled((running && !p.isEmpty()) || !bedFake.isEmpty());
        if (!running || p.isEmpty()) {
            head->setText("-");
            fed->setText("-");
            tempLabel->clear();
            timeLabel->clear();
            return;
        }
        boxes = s["cfs"].toObject();
        unit = s["feed_unit"].toObject();
        tags = s["tags"].toObject();
        if (!built)
            buildHands(p);
        syncBoxes();
        syncUnit();
        if (u1Hands)
            u1Hands->sync(p);
        if (handPad)
            handPad->sync(p);
        {
            // the checkboxes follow the actions' toggled(); block only the triggering
            auto sync = [](const QList<QAction *> &acts, const QJsonArray &v, bool invert) {
                for (qsizetype i = 0; i < acts.size() && i < v.size(); i++) {
                    bool on = v[i].isObject() ? v[i].toObject()["blocked"].toBool() : v[i].toBool() != invert;
                    if (acts[i]->isChecked() != on)
                        acts[i]->setChecked(on);      // setChecked() emits toggled, not triggered
                }
            };
            sync(filamentActs, p["filament"].toArray(), true);
        }
        if (p["doors"].isObject()) {    // the door and the lid: their boxes, and the picture of the machine
            const QJsonObject d = p["doors"].toObject();
            const bool door = d["door_open"].toBool(), lid = d["lid_open"].toBool();
            if (doorAct && doorAct->isChecked() != door)
                doorAct->setChecked(door);
            if (lidAct && lidAct->isChecked() != lid)
                lidAct->setChecked(lid);
            solid->setDoors(door, lid);
        }
        bedPanel->sync(bedFake.isEmpty() ? p["bed_shape"].toObject() : bedFake);

        {   // a gantry on four Z motors: its corners' heights, for the picture of the machine
            QVector<double> corners;
            for (const auto &v : p["gantry"].toArray())
                corners.append(v.toDouble());
            if (corners.size() == 4)
                solid->setGantry(corners);
        }
        {   // a nozzle changer's rack and hot ends, for the picture of the machine
            const QJsonObject ch = p["changer"].toObject();
            QVector<double> px;
            QVector<int> at;
            for (const auto &v : ch["place_x"].toArray())
                px.append(v.toDouble());
            for (const auto &v : ch["at"].toArray())
                at.append(v.toInt());
            solid->setChanger(ch["place_y"].toDouble(), px, at, ch["clamp_open"].toBool());
        }
        if (p["docks"].isObject()) {    // tool heads that each have a dock (the Snapmaker U1): where each head is
            const QJsonObject d = p["docks"].toObject();
            QVector<double> px;
            QVector<int> at;
            for (const auto &v : d["x"].toArray())
                px.append(v.toDouble());
            for (const auto &v : d["at"].toArray())
                at.append(v.toString() == "carriage" ? 1 : v.toString() == "out" ? 2 : 0);
            solid->setDocks(d["y"].toDouble(), px, at, d["tool"].toInt(-1));
            solid->setPlate(d["plate"].toBool(true));       // (taken off by hand: the bare bed)
            lookClosely->sync(p);
        }
        {   // a nozzle changer's hot ends: each one's filament colour, from the spools' tags (the K3's tag board)
            QVector<qint64> rgb;
            for (const auto &v : tags["tags"].toArray()) {
                const QString t = v.toObject()["tag"].toString();
                bool ok = false;
                const qint64 c = t.size() == 40 && v.toObject()["read"].toBool(true) ? t.mid(18, 6).toLongLong(&ok, 16) : -1;
                rgb.append(ok ? c : -1);
            }
            // heads an attached box feeds (attach ID cfs feeds=t0): the spool whose filament is at the head
            for (const auto &v : s["feeds"].toArray()) {
                const int h = v.toObject()["head"].toInt(-1);
                bool ok = false;
                const qint64 c = v.toObject()["colour"].toString().toLongLong(&ok, 16);
                if (h >= 0 && h < 16 && ok) {
                    while (rgb.size() <= h)
                        rgb.append(-1);
                    rgb[h] = c;
                }
            }
            solid->setHotendColours(rgb);
        }
        if (p["selector"].isObject())       // a filament selector on the tool head (the SPARKX i8): its disc in the 3D view
            solid->setSelector(p["selector"].toObject()["angle"].toDouble());

        const QJsonArray heating = p["heating"].toArray();
        head->setText(tr("X %1   Y %2   Z %3").arg(p["x"].toDouble(), 0, 'f', 1).arg(p["y"].toDouble(), 0, 'f', 1).arg(p["z"].toDouble(), 0, 'f', 2));
        fed->setText(tr("%1 mm").arg(plan->filamentUsed(), 0, 'f', 0));
        QString pr;
        if (p.contains("touch")) {
            const QJsonObject t = p["touch"].toObject();
            pr = (t["out"].toBool() ? tr("pin out") : tr("pin in")) + (t["pushed"].toBool() ? tr(", touching") : QString());
        } else if (p.contains("probe")) {
            pr = p["probe"].toBool() ? tr("closed") : tr("open");
        }
        probe->setText(pr.isEmpty() ? tr("built into the bed or nozzle") : pr);
        // what the printer shows (Klipper's), the thermistor's beside it where the two differ (shell::temp)
        const shell::Temp nozzleT = shell::temp(p, "hotend"), bedT = shell::temp(p, "bed"), chamberT = shell::temp(p, "chamber");
        tempLabel->setText(tr("Nozzle %1%3 · bed %2%4").arg(shell::tempText(p, "hotend"), shell::tempText(p, "bed"))
                               .arg(heating[0].toInt() ? tr(" (heating)") : QString(), heating[1].toInt() ? tr(" (heating)") : QString()));
        const QJsonObject shownBy = p["shown"].toObject();
        const bool known = shownBy.contains("hotend") || shownBy.contains("bed"), differ = !std::isnan(nozzleT.at) || !std::isnan(bedT.at);
        tempLabel->setToolTip(!known ? tr("The temperatures at the emulated thermistors (the printer's own readings are unknown: this program does not recognise the thermistor type)")
                              : (shownBy["from"].toString() == "klipper" ? tr("The temperatures the printer shows: read from its Klipper through Moonraker.")
                                                                          : tr("The temperatures the printer shows, computed from its configuration (its thermistors' curves and tables) the way its Klipper reads them - Moonraker is not responding."))
                                    + (differ ? tr("\nIn brackets: the emulated thermistor's own value, where the two differ (this firmware reads that thermistor through its own table, or Klipper lags behind a fast-rising heater).")
                                              : QString()));
        double slow = p["slow"].toDouble(1);
        QString why = p["slow_for"].toString();
        // speed as emulators show it (Dolphin's "Speed: 91%"): the printer's time against real time,
        // 100 % = real time; one figure reads the same for slowing down and, later, fast-forward
        const int speed = slow > 0 ? int(100.0 / slow + 0.5) : 100;
        timeLabel->setText(paused ? tr("paused") : slow > 1.01 ? tr("%1 % of real speed%2").arg(speed).arg(why.isEmpty() ? QString() : tr(" (%1)").arg(why)) : tr("real speed"));
        if (!paused) {
            const bool first = graphs->isEmpty();
            graphs->add(QDateTime::currentMSecsSinceEpoch() / 1000.0, nozzleT.shown, bedT.shown,
                        p["chamber"].isDouble() ? chamberT.shown : std::nan(""), slow > 0 ? 100.0 / slow : 100, nozzleT.at, bedT.at, chamberT.at, nozzleT.computed || bedT.computed);
            if (first)
                graphs->mark(tr("Start"));
            // a USB stick put into its socket
            int in = 0;
            for (const auto &v : s["usb"].toObject()["sticks"].toArray())
                in += v.toObject()["plugged"].toBool();
            if (plugged >= 0 && in > plugged)
                graphs->mark(tr("USB stick in"));
            plugged = in;
        }
        timeLabel->setToolTip(slowDownTip(paused || slow <= 1.01 ? QString() : why)
                              + (paused || slow <= 1.01 ? QString() : tr("\n1 s of the printer's time takes %1 s of real time.").arg(slow, 0, 'f', 2)));

        // strips of lights: red, green, blue for each
        const QJsonArray leds = p["leds"].toArray();
        while (strips.size() < leds.size()) {
            auto *st = new LedStrip;
            ledLayout->addWidget(st);
            strips << st;
        }
        const QJsonArray named = s["led_strips"].toArray();     // (the description's names and colour orders)
        for (qsizetype i = 0; i < leds.size(); i++) {
            const QJsonArray v = leds[i].toArray();
            const QJsonObject n = named.at(i).toObject();
            // as sent to the strip: in its colour order (GRB unless the configuration says otherwise)
            const QString order = n["order"].toString("GRB").toUpper().left(3);
            const int r = qMax(0, order.indexOf('R')), g = order.indexOf('G') < 0 ? 1 : order.indexOf('G'), b = order.indexOf('B') < 0 ? 2 : order.indexOf('B');
            QVector<QColor> c;
            for (qsizetype k = 0; k + 2 < v.size(); k += 3)
                c << QColor(v[k + r].toInt(), v[k + g].toInt(), v[k + b].toInt());
            strips[i]->set(c);
            if (n.contains("name"))
                strips[i]->setName(n["name"].toString());
            strips[i]->setVisible(!c.isEmpty());
        }
        // ... and the strip on the board's own LED controller (the SPARKX i7's twenty): "rrggbb" a light
        const QJsonArray own = s["leds"].toObject()["rgb"].toArray();
        if (!own.isEmpty() && !boardStrip) {
            boardStrip = new LedStrip;
            boardStrip->setToolTip(tr("The printer's light strip, as set by its board"));
            ledLayout->addWidget(boardStrip);
        }
        if (boardStrip) {
            QVector<QColor> c;
            // a light's value is its power; on a screen it is shown as bright as it looks (a dim light is not black)
            auto look = [](int v) { return int(255 * std::pow(v / 255.0, 0.45) + 0.5); };
            for (const auto &v : own) {
                const QColor q("#" + v.toString());
                c << QColor(look(q.red()), look(q.green()), look(q.blue()));
            }
            boardStrip->set(c);
            boardStrip->setVisible(!c.isEmpty());
        }
    }

    std::function<void()> changed;
    ScreenView *screen;

public:
    std::function<void()> openSettings;     // the manager's Settings page for this printer
    std::function<void(const QString &)> openPrinter;      // another printer's window (the A/B comparison's copy)
    std::function<void()> openHardware;     // the manager's Hardware page for this printer (its chips' run mode)

private:
    QWidget *screenPage = nullptr;      // the screen's page
    QList<QDockWidget *> centre;        // the pages of the middle, each a panel in the group of tabs
    QList<QDockWidget *> panels;        // the others: Machine, Graphs, Bed, At the printer, Command
    QHash<QString, QDockWidget *> byName;       // a page's panel by its name ("screen", "klipper", "console" ...)
    QHash<QString, TerminalView *> termOf;      // ... and its terminal, where it is one
    QString front = QStringLiteral("screen");   // the page last come to the front
    QDockWidget *machineDock = nullptr, *graphsDock = nullptr, *bedDock = nullptr, *handsDock = nullptr, *commandDock = nullptr;
    shell::ChipRow *layoutRow = nullptr;
    QWidget *topRow = nullptr, *aboutBox = nullptr;     // the top row, and in it the name with its state
    QMenu *layoutMenu = nullptr, *panelMenu = nullptr;
    QString layout;                     // the layout chosen: "screen", "watch", "debug", "custom", or "named:NAME"
    QByteArray custom;                  // this printer's own arrangement (saveState), kept with the printer
    QString layoutFile;                 // ... in this file of its folder
    QList<QSize> sizesAtPress;
    bool tidying = false;
    bool settled = false;               // the panels are where they are to be (not while a layout places them)
    RunGraphs *graphs = nullptr;
    BedPanel *bedPanel = nullptr;
    QDockWidget *chipsDock = nullptr;
    ChipsView *chipsView = nullptr;
    QDockWidget *filamentDock = nullptr;        // OpenAMS's bridge and AMS units (filament.h)
    fil::FilamentUnits *filamentView = nullptr;
    bool hasUnits = false;                      // the printer has filament units: the view and the "Filament" layout are offered
    QToolBar *crashBar = nullptr;       // the banner's (crashbanner.h)
    CrashBanner *banner = nullptr;
    QSet<QString> crashDismissed;       // the alerts dismissed in this window (shell::crashAlertKey), until the core's status has them
    QJsonObject statusShown;            // the status last displayed
    QToolBar *faultBar = nullptr;       // a fault the firmware reacted to (faults.h)
    FaultBanner *faultBanner = nullptr;
    FaultsPanel *faultsPanel = nullptr;
    QDockWidget *faultsDock = nullptr;
    QMenu *faultsMenu = nullptr;
    QLabel *faultPill = nullptr;
    QLabel *bootPill = nullptr;

    // A boot image of the user's own in place of the printer's system (status's boot_image): an amber
    // pill beside the state, so it isn't forgotten - what this run started from, or the next start's
    void showBootImage(const QJsonObject &s)
    {
        const QJsonObject b = s["boot_image"].toObject();
        const bool running = s["running"].toBool();
        const QString file = b["file"].toString(), now = b["now"].toString();
        const QString text = running && !now.isEmpty() ? tr("Started from %1, not its own system").arg(now)
                             : !file.isEmpty() ? (running ? tr("Next start: %1, not its own system").arg(file) : tr("Starts from %1, not its own system").arg(file))
                                               : QString();
        QString tip = tr("A boot image of your own runs in place of the system on the printer's disk; the disk stays connected. Change it in the launcher's Settings, under Boot image.");
        if (running && b["pending"].toBool())
            tip += QStringLiteral("\n") + (file.isEmpty() ? tr("From the next start: the printer's own system.") : tr("From the next start: %1.").arg(file));
        bootPill->setVisible(!text.isEmpty());
        if (text.isEmpty())
            return;
        bootPill->setText(text);
        bootPill->setToolTip(tip);
        const shell::Look look = shell::look();
        const QString css = QStringLiteral("background: %1; color: %2; border-radius: 10px; padding: 3px 10px; font-size: %3px; font-weight: 600;")
                                .arg(look.waitBack.name(), look.waitText.name()).arg(look.small());
        if (css != bootPill->styleSheet())
            bootPill->setStyleSheet(css);
    }
    QMap<int, QString> faultsWere;      // each fault's state at the last status: on, armed, waiting (Klipper's console's lines)
    bool faultsSeen = false;
    double flashShown = double(QDateTime::currentMSecsSinceEpoch()) / 1000.0;     // the newest chip flashed shown on the status line
    QString crashDir;                   // the printer's folder (the status's dir): where its crash reports are
    QDockWidget *vibDock = nullptr;
    QDockWidget *capDock = nullptr;
    CapturePane *capPane = nullptr;
    VibrationPane *vibPane = nullptr;
    QPushButton *vibLabel = nullptr, *abLabel = nullptr;
    QAction *recordAct = nullptr;
    QJsonObject bedFake;                // (the selftest's "bedsaid")
    QLabel *nameLabel = nullptr, *pill = nullptr;
    QJsonObject jobObj;                 // the job as the printer's service last said it (empty: not known)
    double runStarted = 0;              // the run the graphs are of
    int plugged = -1;                   // USB sticks in its socket at the last look
    KlipperLog *klipperLog = nullptr;
    TweaksPage *tweaksPage = nullptr;
    U1Hands *u1Hands = nullptr;         // a printer with docks: its heads, plate and mains by hand
    HandPad *handPad = nullptr;         // a printer with the Creator 5's holders: the carriage pushed by hand
    LookClosely *lookClosely;           // a U1's dock close up (lookclosely.h)
    UsbPage *usbPage = nullptr;
    AttachSection *attachSection = nullptr;
    QList<TerminalView *> terminals;
    QList<SerialPage *> serialPages;    // the console's and the shell's, attached only when asked
    AdbPage *adbPage = nullptr;
    FilesPage *filesPage = nullptr;
    int shellTabs = 0;
    MachineView *plan;
    Machine3D *solid;
    QMenu *hands, *network, *job;
    QMenu *mountMenu;                   // View > Screen mounted (showMount)
    QActionGroup *mountTurns;
    QStringList mountLabels;
    QJsonObject mountStatus;            // the status it was made from
    QAction *jobNote;
    shell::OneLine *jobLabel;           // the job's line, at the left of the status line
    QLabel *tweakLabel;
    QString lastGcode;
    QLineEdit *gcodeLine = nullptr;
    QLabel *gcodeAnswer = nullptr;
    QStringList gcodeSent;
    int gcodeAt = 0;
    bool jobBusy = false, hasNetwork = false;
    QString jobState;                   // the job as last said on the printer's network ("printing", "idle" ...); empty: not known
    bool stopping = false;              // "Stop the print" was chosen and the printer still says it prints
    QElapsedTimer stoppingSince;
    QString webUi;                      // the printer's own web page, by name ("Mainsail"), where it has one
    QString jobService;                 // what jobs are asked of, as found on its network: "moonraker", "creality", or none yet
    QString klippyState;                // Klipper's state as Moonraker said it when the services were looked for
    int netPort = 0;                    // the printer's net_port (its 80; +1: 9999, +2: 4408, +3: 7125)
    QWidget *handsPanel, *ledBox;
    QVBoxLayout *handsLayout, *ledLayout;
    QFormLayout *probeRow;
    plastic::Plastic *plasticView = nullptr;    // the simulated plastic (plastic.h)
    QAction *pauseAct, *startAct = nullptr, *restartAct = nullptr, *offAct = nullptr, *restartKlipperAct = nullptr;
    QPushButton *restartKlipperNow = nullptr;      // (on the status line while a message there offers it)
    bool startBusy = false;
    QList<QAction *> filamentActs;
    QAction *doorAct = nullptr, *lidAct = nullptr;     // the door switches (status "doors")
    QList<LedStrip *> strips;
    LedStrip *boardStrip = nullptr;
    QLabel *head, *fed, *probe, *timeLabel, *tempLabel;
    SoundButton *soundButton = nullptr;

    // The reasons the chips' simulator gives for slowing time (printer_boards.c, status
    // "slow_for", joined by ", "), each explained for a tooltip on the status bar's time.
    static QString slowDownTip(const QString &why)
    {
        static const QList<QPair<QString, const char *>> explained = {
            {"keeping chips in sync", QT_TRANSLATE_NOOP("Tip", "keeping chips in sync: during homing and probing the printer's chips must answer each other within a deadline, so the emulator slows time until they do")},
            {"a chip fell behind", QT_TRANSLATE_NOOP("Tip", "a chip fell behind: the emulator of one of the printer's chips fell behind the clock - most often because your computer is busy with other work - so time is slowed for all of them until it has caught up")},
            {"your computer is busy", QT_TRANSLATE_NOOP("Tip", "your computer is busy: the printer's own computer is working and got less of your computer's time than it needs, so time is slowed until it has caught up")},
            {"printer's computer busy", QT_TRANSLATE_NOOP("Tip", "printer's computer busy: the processors of the printer's own computer are working flat out, so time is slowed to give its programs (Klipper) the time they would have on the real board")},
            {"co-processor behind", QT_TRANSLATE_NOOP("Tip", "co-processor behind: the printer's controller core inside its main chip fell behind the clock, so time is slowed until it has caught up")},
            // (named only while a fixed slow-down set by hand is in force: printer_boards.c boards_get_status)
            {"measuring vibrations", QT_TRANSLATE_NOOP("Tip", "measuring vibrations: an accelerometer is measuring, and a fixed slow-down for that was set for this printer by hand (the launcher's Settings: Fixed slow-down). Without it, time slows only where it must, by itself.")},
            {"probing", QT_TRANSLATE_NOOP("Tip", "probing: a probe that another chip reads is coming down, and a fixed slow-down for that was set for this printer by hand (the launcher's Settings: Fixed slow-down). Without it, time slows only where it must, by itself.")},
        };
        QStringList lines;
        for (const QString &w : why.split(", ", Qt::SkipEmptyParts)) {
            QString line = w;
            for (const auto &e : explained)
                if (e.first == w)
                    line = QCoreApplication::translate("Tip", e.second);
            lines << line;
        }
        return lines.isEmpty() ? QString() : QObject::tr("Time in the emulator runs slower than real time because:\n") + lines.join("\n");
    }
    QString title, networkSig;
    QGridLayout *screenGrid = nullptr;
    KnobPanel *knobPanel = nullptr;
    ScreenView *touchView = nullptr;    // the SV08's HDMI touch screen above its knob LCD (screen=both)
    double zoom = 0;    // the screen fills the window unless a scale is chosen in View
    bool busy = false, built = false, running = false, sized = false, deleted = false;
    QJsonObject boxes;                  // the printer's filament boxes, as its status has them
    QList<QCheckBox *> boxChecks;       // 17 for each box: its four slots' four, and its cable
    QSet<int> emptied;                  // slots whose spool was run empty here (and not taken out)
    QJsonObject unit;                   // the printer's filament feed unit (CFS nano), as its status has it
    QList<QCheckBox *> unitChecks;      // 13: its four inlets' three, and its cable
    QSet<int> unitEmptied;
    QJsonObject tags;                   // ... and the board that reads its spools' tags
    QList<QCheckBox *> tagChecks;       // 4: a spool's tag is not read
};

// ---------------------------------------------------------------------------------------------
// Making a printer

// The preset dials a new printer starts with: the last used, kept in the launcher's Preferences
static QString newPrinterPreset(const QString &dial)
{
    return QSettings().value("preferences/new-printer-" + dial, dial == "print" ? "accurate" : "mixed").toString();
}

// The Hardware dial of a new printer of this model. A model that is made on a hardware file of
// its own (one with a template: the core says "default_hardware") starts with its controller
// chips simulated - the visible, preselected choice - unless another was made for such a model
// before; that choice has a key of its own, so that "Mixed" used last on other models does not
// undo it. (key, preset)
static QPair<QString, QString> newPrinterHardware(const QString &model)
{
    const QJsonObject v = take(nvm_tweaks_model_json(model.toUtf8().constData(), "{}"));
    const QString d = v["default_hardware"].toString();
    // (a model taken off the list of those proven with simulated chips: "Mixed", its chips emulated, each time - not
    // the choice made last for another model, which may have been "Simulated")
    if (v["chips_by_hand"].toBool())
        return {QStringLiteral("preferences/new-printer-hardware-by-hand"), QStringLiteral("mixed")};
    if (d.isEmpty())
        return {QStringLiteral("preferences/new-printer-hardware"), newPrinterPreset("hardware")};
    const QString key = QStringLiteral("preferences/new-printer-hardware-template");
    return {key, QSettings().value(key, d).toString()};
}

// Developer access (our adb service and a root shell) for a new printer: on unless switched off, the
// last choice kept in the launcher's Preferences (under a key of its own: the earlier one was
// written "off" by every printer made while off was the default)
static bool newPrinterDeveloper()
{
    return QSettings().value("preferences/new-printer-adb", true).toBool();
}

// A scroll area that asks for the room its content needs (a plain one asks for little): a dialog
// around it is as high as its content where the screen has the room, and scrolls where it has not.
class FitScrollArea : public QScrollArea
{
public:
    FitScrollArea()
    {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    QSize sizeHint() const override
    {
        if (!widget())
            return QScrollArea::sizeHint();
        const int bar = verticalScrollBar()->sizeHint().width();
        // (the content is as wide as the view: it never scrolls sideways)
        const int w = isVisible() && viewport()->width() > 50 ? viewport()->width() : widget()->sizeHint().width();
        // (word-wrapped texts: as high as they are at the width there is)
        const int h = widget()->hasHeightForWidth() ? qMax(widget()->heightForWidth(w), widget()->minimumSizeHint().height()) : widget()->sizeHint().height();
        return QSize(widget()->sizeHint().width() + bar, h);
    }
    QSize minimumSizeHint() const override
    {
        return QSize(widget() ? widget()->minimumSizeHint().width() + verticalScrollBar()->sizeHint().width() : 0, 200);
    }

protected:
    // the content's own needs changed (another model's rows, a longer entry): the dialog is asked again
    bool eventFilter(QObject *o, QEvent *e) override
    {
        const bool r = QScrollArea::eventFilter(o, e);
        if (o == widget() && e->type() == QEvent::LayoutRequest)
            updateGeometry();
        return r;
    }
};

// The New printer dialog's "Operating system" menu: its list has the versions under their systems' headings, the
// box shows the chosen one's whole name (the item's Qt::UserRole + 1)
class OsCombo : public QComboBox
{
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QStylePainter p(this);
        p.setPen(palette().color(QPalette::Text));
        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        const QString whole = currentData(Qt::UserRole + 1).toString();
        if (!whole.isEmpty())
            opt.currentText = whole;
        p.drawComplexControl(QStyle::CC_ComboBox, opt);
        p.drawControl(QStyle::CE_ComboBoxLabel, opt);
    }
};

class NewPrinterDialog : public QDialog
{
public:
    explicit NewPrinterDialog(QWidget *parent) : QDialog(parent)
    {
        setWindowTitle(tr("New printer"));
        // the choices in a scroll area (the presets' Advanced rows make them taller than a small screen);
        // the progress and the buttons under it, always in reach
        auto *whole = new QVBoxLayout(this);
        auto *body = new QWidget;
        auto *l = new QVBoxLayout(body);
        l->setContentsMargins(0, 0, 0, 0);
        scroll = new FitScrollArea;
        scroll->setWidget(body);
        whole->addWidget(scroll, 1);
        auto *top = new QHBoxLayout;
        models = new QListWidget;
        models->setMinimumWidth(190);
        models->setMaximumWidth(230);
        auto *left = new QVBoxLayout;
        left->addWidget(models, 1);
        // only what has been seen to work, unless asked: untested printers, and those the
        // emulator cannot run yet (shown with the reason, and not to be made)
        untested = new QCheckBox(tr("Show untested printers"));
        untested->setToolTip(tr("Also list printers that have never been run in emulation, and those that can't be yet"));
        untested->setChecked(QSettings().value("new-printer/untested", false).toBool());
        left->addWidget(untested);
        top->addLayout(left);
        about = new QLabel;
        about->setWordWrap(true);
        about->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        about->setMinimumWidth(360);
        about->setTextFormat(Qt::RichText);
        top->addWidget(about, 1);
        l->addLayout(top);
        auto *form = new QFormLayout;
        name = new QLineEdit;
        name->setMaxLength(60);
        form->addRow(tr("Name"), name);
        source = new QComboBox;
        source->addItem(tr("New, from the firmware (factory fresh)"), QString());
        form->addRow(tr("Storage"), source);
        // a printer made from its owner's eMMC (the Creator 5): the chips' firmware from a folder, or the image's own
        chips = new QComboBox;
        chips->setToolTip(tr("The controller chips' firmware: a folder with mainBoardGD.hex, eBoard.hex, heaterBoard.hex and levelBoard.hex "
                             "(OpenCreator's Kalico builds or FlashForge's own), or the FlashForge firmware in the image"));
        chips->addItem(tr("FlashForge's, from the image"), QString());
        chips->addItem(tr("Choose a folder..."), QStringLiteral("?"));
        form->addRow(tr("Chip firmware"), chips);
        chipsLabel = form->labelForField(chips);
        // the operating system (`os_choice`): the maker's versions, the printer's other firmware lines, other systems;
        // and the boot loader of a new image, on boards that have a choice (the Ingenic ones)
        osBox = new OsCombo;
        osBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        osBox->view()->setTextElideMode(Qt::ElideNone);
        osBox->setToolTip(tr("The system the printer is created with. The default is the version scribbler was tested with"));
        form->addRow(tr("Operating system"), osBox);
        osNote = new QLabel;
        osNote->setWordWrap(true);
        osNote->setTextFormat(Qt::RichText);
        form->addRow(QString(), osNote);
        loader = new QComboBox;
        loader->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        loader->setToolTip(tr("What starts the firmware. Creality's own comes from a factory package for the board's family, with the partition table; nocryboot is the nocry project's open replacement, downloaded from its releases"));
        form->addRow(tr("Boot loader"), loader);
        // a touch screen with a processor of its own (the QIDI Plus 4's): the version it is told in place of the printer
        // software's own (`create`'s screen_version; the Settings page has it afterwards)
        screenRow = new QWidget;
        auto *sr = new QHBoxLayout(screenRow);
        sr->setContentsMargins(0, 0, 0, 0);
        screenVersion = new QComboBox;
        screenVersion->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        screenVersion->setAccessibleName(tr("Version the screen is told"));
        sr->addWidget(screenVersion);
        screenNumber = new QSpinBox;
        screenNumber->setRange(0, 2147483647);
        screenNumber->setAccessibleName(tr("Version number the screen is told"));
        screenNumber->hide();
        sr->addWidget(screenNumber);
        sr->addStretch(1);
        form->addRow(tr("Screen version"), screenRow);
        screenNote = new QLabel;
        screenNote->setWordWrap(true);
        screenNote->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        screenNote->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);     // (a wrapped row: genericprinter.h)
        form->addRow(QString(), screenNote);
        screenRows << screenRow << form->labelForField(screenRow) << screenNote << form->labelForField(screenNote);
        connect(screenVersion, &QComboBox::activated, this, [this] { screenChosen(); });
        connect(screenNumber, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { screenChosen(); });
        // a Klipper printer of the user's own (a generic model): the card image, printer.cfg and the chips' firmware instead
        for (QWidget *w : {static_cast<QWidget *>(source), static_cast<QWidget *>(osBox), static_cast<QWidget *>(osNote), static_cast<QWidget *>(loader)})
            makerRows << w << form->labelForField(w);
        generic = new GenericFiles(this);
        generic->addTo(form, 1);
        generic->changed = [this] { pick(models->currentRow()); };
        l->addLayout(form);
        // the two dials (print experience, hardware) and, with Advanced, each setting they set
        dials = new PresetDials;
        l->addWidget(dials);
        // developer access: our adb service and a root shell, put into the new printer's storage
        // (`create`'s adb=on shell=on; the daemon comes with this program). Only now, when it is made.
        developer = new QCheckBox(tr("adb access"));
        developer->setToolTip(tr("Installs an adb service without a password (nocry-adbd) on the new printer: "
                                 "the adb page of its window, \"scribbler adb\", and \"adb connect 127.0.0.1:PORT\" from this computer. "
                                 "Recipes and golden printers need it. It can only be chosen now, when the printer is created."));
        wantDeveloper = newPrinterDeveloper();
        l->addWidget(developer);
        developerNote = new QLabel;
        developerNote->setWordWrap(true);
        developerNote->setIndent(22);
        developerNote->hide();
        l->addWidget(developerNote);
        connect(developer, &QCheckBox::clicked, this, [this](bool on) { wantDeveloper = on; });
        // the root shell on the board's spare serial port: a box of its own, off unless ticked (`create`'s shell=on)
        serialShell = new QCheckBox(tr("Root shell on a spare serial port (the Shell page of the printer's window; can only be chosen now)"));
        serialShell->setToolTip(tr("Adds a start-up script to the new printer that runs a root shell without a password on its spare serial port. "
                                   "It can only be chosen now, when the printer is created."));
        l->addWidget(serialShell);
        // a tweak, less faithful than the printer (off unless chosen, every time): the first-start pages and the
        // calibration written as done (`create`'s skip_setup=on; the Tweaks tab has it afterwards)
        skipSetup = new QCheckBox(tr("Skip the first-start pages and calibration (a tweak: less faithful; changes files on the printer's disk)"));
        l->addWidget(skipSetup);
        skipSetupNote = new QLabel;
        skipSetupNote->setWordWrap(true);
        skipSetupNote->setIndent(22);
        l->addWidget(skipSetupNote);
        log = new QPlainTextEdit;
        log->setReadOnly(true);
        log->setMaximumBlockCount(500);
        log->setFixedHeight(120);
        log->hide();
        whole->addWidget(log);
        bar = new QProgressBar;
        bar->setRange(0, 0);
        bar->hide();
        whole->addWidget(bar);
        buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        make = buttons->addButton(tr("Create"), QDialogButtonBox::AcceptRole);
        // (why Create waits, beside it: a generic printer's files)
        auto *foot = new QHBoxLayout;
        waitReason = new QLabel;
        waitReason->setEnabled(false);
        foot->addWidget(waitReason, 1);
        foot->addWidget(buttons);
        whole->addLayout(foot);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(make, &QPushButton::clicked, this, [this] { go(); });
        connect(models, &QListWidget::currentRowChanged, this, [this](int row) {
            wantedOs.clear();       // (another printer: its own default)
            pick(row);
        });
        connect(name, &QLineEdit::textEdited, this, [this] { named = true; });
        connect(osBox, &QComboBox::activated, this, [this](int i) { chooseOs(osBox->itemData(i, Qt::UserRole).toString()); });
        connect(source, &QComboBox::activated, this, [this] {
            // the eMMC from a folder of dumps or an image file, chosen now (the Creator 5)
            const QString d = source->currentData().toString();
            if (d == "?dumps" || d == "?image") {
                const QString last = QSettings().value("new-printer/emmc-dir").toString();
                const QString f = d == "?dumps" ? QFileDialog::getExistingDirectory(this, tr("Folder with the printer's eMMC dumps (mmcblk0-first8M.img, mmcblk0p1.img ...)"), last)
                                                : QFileDialog::getOpenFileName(this, tr("An eMMC image of the printer"), last, tr("Disk images (*.img *.bin);;All files (*)"));
                if (!f.isEmpty()) {
                    QSettings().setValue("new-printer/emmc-dir", QFileInfo(f).absolutePath());
                    source->insertItem(0, (d == "?dumps" ? tr("The dumps in %1") : tr("A copy of %1")).arg(QFileInfo(f).fileName()), f);
                }
                source->setCurrentIndex(0);
            }
            pick(models->currentRow());
        });
        connect(chips, &QComboBox::activated, this, [this] {
            if (chips->currentData().toString() == "?") {
                const QString f = QFileDialog::getExistingDirectory(this, tr("Folder with the chips' firmware (mainBoardGD.hex, eBoard.hex, heaterBoard.hex, levelBoard.hex)"),
                                                                    QSettings().value("new-printer/chips-dir").toString());
                if (!f.isEmpty()) {
                    QSettings().setValue("new-printer/chips-dir", f);
                    chips->insertItem(1, tr("From %1").arg(QDir::toNativeSeparators(f)), f);
                }
                chips->setCurrentIndex(f.isEmpty() ? 0 : 1);
            }
        });

        const QJsonObject r = take(nvm_models_json());
        all = r["models"].toArray();
        firmwareDir = r["firmware_dir"].toString();
        for (const auto &v : r["images"].toArray())
            images << v.toString();
        fillSources(false);
        connect(untested, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("new-printer/untested", on);
            fill();
        });
        fill();
    }

    QString made;       // the new printer's id
    bool madeOwn = false;       // ... a Klipper printer of the user's own (its Hardware page is shown next)
    // For the selftest: "model ID", "name TEXT", "source PATH" and "chips DIR" (an eMMC's printer), "screen_version program|off|N", "make",
    // and the dials' words (PresetDials::play)
    void play(const QString &what, const QString &arg)
    {
        if (what == "model") {
            for (int i = 0; i < groups.size(); i++)
                for (const auto &v : groups.at(i))
                    if (v.toObject()["id"].toString() == arg) {
                        list.replace(i, v);
                        models->setCurrentRow(i);
                        pick(i);
                    }
        } else if (what == "source") {
            // an eMMC image file or a folder of dumps, as if chosen in the file dialog
            source->insertItem(0, QFileInfo(arg).fileName(), arg);
            source->setCurrentIndex(0);
            pick(models->currentRow());
        } else if (what == "chips") {
            chips->insertItem(1, arg, arg);
            chips->setCurrentIndex(1);
        } else if (what == "os") {      // "os ID": an operating system of the menu, as if chosen there; "os menu": its list opened
            if (arg == "menu")
                osBox->showPopup();
            else
                chooseOs(arg);
        } else if (what == "boot") {
            if (loader->findData(arg) >= 0)
                loader->setCurrentIndex(loader->findData(arg));
        } else if (what == "name") {
            name->setText(arg);
            named = true;
        } else if (what == "developer") {
            wantDeveloper = arg == "on";
            pick(models->currentRow());
        } else if (what == "skip_setup") {
            skipSetup->setChecked(arg == "on" && skipSetup->isEnabled());
        } else if (what == "screen_version") {     // "screen_version program|off|N": as chosen in "Screen version"
            bool number = false;
            const int n = arg.toInt(&number);
            screenVersion->setCurrentIndex(qMax(0, screenVersion->findData(number ? QStringLiteral("number") : arg)));
            if (number)
                screenNumber->setValue(n);
            screenChosen();
        } else if (what == "make") {
            go();
        } else if (what == "scroll") {      // "scroll end": the choices' bottom in view (a grab of the lower half)
            scroll->verticalScrollBar()->setValue(arg == "end" ? scroll->verticalScrollBar()->maximum() : 0);
        } else if (generic->play(what, arg)) {
        } else {
            dials->play(what, arg);
        }
    }

private:
    // the models to choose from: those seen to work, or all of them
    void fill()
    {
        const QString was = models->currentRow() >= 0 && models->currentRow() < list.size() ? list.at(models->currentRow()).toObject()["id"].toString() : QString();
        QSignalBlocker b(models);
        models->clear();
        list = QJsonArray();
        groups.clear();
        int at = 0;
        const auto shown = [this](const QJsonObject &m) { return m["state"].toString() == "works" || untested->isChecked(); };
        for (const auto &v : all) {
            const QJsonObject head = v.toObject();
            if (head.contains("line_of"))
                continue;       // (a firmware line of another printer: in that one's row)
            // the printer's firmware lines that are shown, its own first; the one seen to work is offered
            QJsonArray members;
            for (const auto &o : all) {
                const QJsonObject m = o.toObject();
                if ((m["id"] == head["id"] || m["line_of"] == head["id"]) && shown(m))
                    members.append(m);
            }
            if (members.isEmpty())
                continue;
            QJsonObject m = members.at(0).toObject();
            for (const auto &o : members)
                if (o.toObject()["id"].toString() == was)
                    m = o.toObject();
            bool works = false;
            for (const auto &o : members)
                works = works || o.toObject()["state"].toString() == "works";
            if (m["state"].toString() != "works" && works && m["id"].toString() != was)
                for (const auto &o : members)
                    if (o.toObject()["state"].toString() == "works") {
                        m = o.toObject();
                        break;
                    }
            auto *it = new QListWidgetItem(head["name"].toString());
            if (!head["can_make"].toBool(true)) {
                it->setText(tr("%1 (not yet)").arg(head["name"].toString()));
                it->setForeground(palette().brush(QPalette::Disabled, QPalette::Text));
            } else if (!works) {
                it->setText(tr("%1 (untested)").arg(head["name"].toString()));
            }
            if (m["id"].toString() == was)
                at = list.size();
            models->addItem(it);
            list.append(m);
            groups.append(members);
        }
        b.unblock();
        models->setCurrentRow(at);
        pick(at);
    }

    void pick(int row)
    {
        if (row < 0 || row >= list.size()) {
            about->clear();
            make->setEnabled(false);
            osBox->clear();
            osNote->clear();
            loader->clear();
            return;
        }
        const QJsonObject m = list.at(row).toObject();
        // a Klipper printer of the user's own: its files instead of the maker's storage, firmware line and boot loader
        const bool own = m["generic"].toBool();
        generic->setModel(own ? m["id"].toString() : QString());
        if (own)
            generic->setSystems(m["systems"].toArray());
        generic->setShown(own);
        for (QWidget *w : std::as_const(makerRows))
            if (w)
                w->setVisible(!own);
        // a printer made from its owner's eMMC (the Creator 5): no "new, from the firmware"; its chips' firmware chosen
        const bool fromEmmc = !m["source_needed"].toArray().isEmpty();
        fillSources(fromEmmc);
        chips->setVisible(m["chips_folder"].toBool());
        if (chipsLabel)
            chipsLabel->setVisible(m["chips_folder"].toBool());
        const QString chosenSource = source->currentData().toString();
        const bool sourceChosen = !chosenSource.isEmpty() && !chosenSource.startsWith('?');
        const bool fresh = source->currentData().toString().isEmpty();     // (not a copy of an image)
        // its operating systems (one: nothing to choose); a copy of an image keeps the one in it
        if (own) {
            osBox->clear();
            osNote->clear();
            osNote->hide();
        } else {
            fillSystems(row, m, fresh || fromEmmc);
        }
        // its boot loaders, the usual one first (none: the firmware brings its own)
        const QString hadLoader = loader->currentData().toString();
        loader->clear();
        for (const auto &v : m["boot_loaders"].toArray())
            loader->addItem(v.toString() == "factory" ? tr("Creality's (from a factory package for the board's family)")
                            : v.toString() == "nocryboot" ? tr("nocryboot (open, from the nocry project)") : v.toString(), v.toString());
        if (loader->count() == 0)
            loader->addItem(tr("Included with the firmware"), QString());
        else if (!fresh)
            loader->setItemText(0, tr("As in the image"));
        loader->setCurrentIndex(fresh ? qMax(0, loader->findData(hadLoader)) : 0);
        loader->setEnabled(loader->count() > 1 && fresh);
        const QJsonArray b = m["bed"].toArray();
        const bool can = m["can_make"].toBool(true);
        QString text = tr("<h3>%1 %2</h3><p>%3</p>").arg(m["maker"].toString(), m["name"].toString(), m["about"].toString().toHtmlEscaped());
        if (b.size() == 3)
            text += tr("<p>Bed %1 x %2 mm, %3 mm high.</p>").arg(b[0].toInt()).arg(b[1].toInt()).arg(b[2].toInt());
        if (!can) {
            text += tr("<p><b>Cannot be emulated yet.</b> %1</p>").arg(m["why"].toString().toHtmlEscaped());
        } else {
            if (!m["tested_version"].toString().isEmpty())
                text += tr("<p>Tested with firmware version %1.</p>").arg(m["tested_version"].toString().toHtmlEscaped());
            if (!m["proven"].toString().isEmpty())
                text += tr("<p><b>Tried so far:</b> %1</p>").arg(m["proven"].toString().toHtmlEscaped());
            if (fromEmmc)
                text += "<p>" + m["firmware"].toObject()["where"].toString().toHtmlEscaped() + "</p>";
            else if (!own)
            text += "<p>" + (m["firmware_at_hand"].toBool() ? tr("Firmware ready.")
                             : m["can_fetch"].toBool() ? fetchWords(m["id"].toString())
                             : tr("<b>Firmware missing.</b> Put the file in %1").arg(firmwareDir.toHtmlEscaped())) + "</p>";
        }
        about->setText(text);
        if (!named)
            name->setText(tr("My %1").arg(m["name"].toString()));
        make->setEnabled(can && (own ? generic->waiting().isEmpty() : fromEmmc ? sourceChosen : (m["firmware_at_hand"].toBool() || m["can_fetch"].toBool())));
        waitReason->setText(can && own && !working ? generic->waiting() : QString());
        name->setEnabled(can);
        source->setEnabled(can);
        osBox->setEnabled(osBox->isEnabled() && can);
        loader->setEnabled(loader->isEnabled() && can);
        if (m["id"].toString() != dialsModel) {
            dialsModel = m["id"].toString();
            const auto hardware = newPrinterHardware(dialsModel);
            hardwareKey = hardware.first;
            dials->setModel(dialsModel, newPrinterPreset("print"), hardware.second);
            // (a generic printer's chips: simulated, the only way they run today)
            dials->holdHardware(own ? QStringLiteral("simulated") : QString(), own ? tr("The only choice for these boards today.") : QString());
        }
        dials->setEnabled(can);
        // developer access: what this model can have of it (greyed with the reason where it
        // cannot), and what it changes about this printer besides
        const QJsonObject dev = m["developer"].toObject();
        const bool devCan = can && dev["can"].toBool() && (fresh || dev["copy"].toBool());
        developer->setEnabled(devCan && dev["adb"].toBool());
        developer->setChecked(developer->isEnabled() && wantDeveloper);
        // (the serial shell is asked for each time: never on by itself)
        serialShell->setEnabled(devCan && dev["shell"].toBool());
        if (!serialShell->isEnabled())
            serialShell->setChecked(false);
        const QString devNote = !can ? QString()
                                : !dev["can"].toBool() ? dev["why"].toString()
                                : !devCan ? tr("Only for a new printer's storage, not for a copy of an existing image.")
                                : !dev["adb"].toBool() ? dev["note"].toString()
                                : (tr("Can only be chosen now. Installs scribbler's small adb service (nocry-adbd) on the printer's disk.") + " " + dev["note"].toString()).trimmed();
        developerNote->setText(devNote);
        developerNote->setEnabled(devCan);
        developerNote->setVisible(!devNote.isEmpty());
        // the first-start pages and calibration skipped: where it has been worked out, for a new printer from the firmware
        const QJsonObject skip = m["skip_setup"].toObject();
        const bool skipCan = can && skip["can"].toBool() && fresh;
        if (!skipCan)
            skipSetup->setChecked(false);
        skipSetup->setEnabled(skipCan);
        skipSetup->setToolTip(tr("The printer starts ready, at its home screen: what its first-start pages and device calibration would save is written "
                                 "to its storage now, with the calibration results measured on this simulated printer. Less faithful than the real printer; "
                                 "shown in its window while on, and in the Tweaks tab, where you can turn it off again while the printer is off."));
        skipSetupNote->setText(!can ? QString()
                               : !skip["can"].toBool() ? skip["why"].toString()
                               : !fresh ? tr("Only for a new printer from the firmware.")
                               : skip["writes"].toString().isEmpty() ? tr("Skips %1.").arg(skip["skips"].toString())
                               : tr("Skips %1. Written on the printer's disk: %2.").arg(skip["skips"].toString(), skip["writes"].toString()));
        skipSetupNote->setEnabled(skipCan);
        skipSetupNote->setVisible(!skipSetupNote->text().isEmpty());
        // the version its serial touch screen is told (the QIDI Plus 4's): the screen program's own unless chosen
        screenInfo = m["serial_screen"].toObject();
        for (QWidget *w : std::as_const(screenRows))
            if (w)
                w->setVisible(!screenInfo.isEmpty());
        if (!screenInfo.isEmpty()) {
            const QString was = screenVersion->currentData().toString();
            QSignalBlocker b(screenVersion);
            screenVersion->clear();
            screenVersion->addItem(tr("%1, the screen program's own (no version notice)").arg(screenInfo["version"].toInt()), QStringLiteral("program"));
            screenVersion->addItem(tr("Another number"), QStringLiteral("number"));
            screenVersion->addItem(tr("The printer software's own, as on a real Plus 4"), QStringLiteral("off"));
            screenVersion->setCurrentIndex(qMax(0, screenVersion->findData(was)));
            screenVersion->setEnabled(can);
            screenNumber->setEnabled(can);
            screenChosen();
        }
        fit();
    }

    // the note under "Screen version", for what is chosen there (and the number's box, for "Another number")
    void screenChosen()
    {
        const QString c = screenVersion->currentData().toString();
        const int own = screenInfo["version"].toInt(), says = screenInfo["image_says"].toInt();
        // (what the program shows itself as on its notice: "UI 213" for 20103)
        const QString label = screenInfo["label"].isString() ? tr(" (UI %1)").arg(screenInfo["label"].toString()) : QString();
        screenNumber->setVisible(c == "number");
        const QString notice = tr("\"UI version doesn't match firmware\"");
        screenNote->setText(
            c == "off" ? tr("The screen is told the printer software's own version: %1 on QIDI's June 2024 image. Its program%2 expects %3, so the screen "
                            "shows %4, as a real Plus 4 with these versions does. The notice blocks nothing.").arg(says).arg(label).arg(own).arg(notice)
            : c == "number" ? tr("The screen is told %1 in place of the printer software's %2. Unless that is the number its program%3 expects (%4), it shows %5. "
                                 "Only what the screen is told changes, not the printer's software.").arg(screenNumber->value()).arg(says).arg(label).arg(own).arg(notice)
                            : tr("The screen is told %1, the number its program%2 expects, in place of the printer software's %3 (QIDI's June 2024 image), so it "
                                 "shows no version notice. A real Plus 4 with these versions shows %4. Only what the screen is told changes, not the printer's "
                                 "software; you can change this later in Settings.").arg(own).arg(label).arg(says).arg(notice));
        fit();
    }

    // The operating system menu for the row's printer (models.json's model `m`, as its "systems" list them, `os_choice`):
    // one heading for each system when there is more than one, the default chosen unless another one was; the note under it.
    void fillSystems(int row, const QJsonObject &m, bool fresh)
    {
        osBox->clear();
        osNote->clear();
        // (the menu is the row's printer's - its first line's - whichever line is chosen; "the default" is its default)
        const QJsonObject head = groups.value(row).isEmpty() ? m : groups.at(row).at(0).toObject();
        osEntries = head["systems"].toArray();
        if (!fresh) {
            osBox->addItem(tr("As in the image"));
            osBox->setEnabled(false);
            osNote->hide();
            return;
        }
        auto *items = qobject_cast<QStandardItemModel *>(osBox->model());
        auto heading = [](const QJsonObject &e) { return e["kind"].toString() == "planned" ? tr("Other systems") : e["system"].toString(); };
        QStringList headings;
        for (const auto &v : std::as_const(osEntries))
            if (!headings.contains(heading(v.toObject())))
                headings << heading(v.toObject());
        const bool headed = headings.size() > 1;
        QString last;
        int chosen = -1, fallback = -1, widest = 0;
        for (int i = 0; i < osEntries.size(); i++) {
            const QJsonObject e = osEntries.at(i).toObject();
            if (headed && heading(e) != last) {
                last = heading(e);
                auto *h = new QStandardItem(last);
                h->setFlags(Qt::NoItemFlags);
                QFont f = h->font();
                f.setBold(true);
                h->setFont(f);
                items->appendRow(h);
            }
            const QString where = e["where"].toString(), version = e["version"].toString();
            QStringList says;
            if (where == "here" || where == "download") {
                if (e["tested"].isBool())
                    says << (e["tested"].toBool() ? tr("tested") : tr("untested"));
                if (where == "download")
                    says << tr("downloaded when you create it");
            } else if (where == "later") {
                says << tr("coming later (no image yet)");
            } else if (where == "yours") {
                says << tr("from your printer's storage");
            } else {
                says << tr("not on this computer");
            }
            if (e["default"].toBool())
                says << tr("the default");
            const QString label = headed && !version.isEmpty() ? version : e["name"].toString();
            auto *it = new QStandardItem((headed ? QStringLiteral("   ") : QString()) + label + (says.isEmpty() ? QString() : " - " + says.join(", ")));
            const QString whole = e["tested"].isBool() && (where == "here" || where == "download")
                                      ? tr("%1 (%2)").arg(e["name"].toString(), e["tested"].toBool() ? tr("tested") : tr("untested"))
                                      : e["name"].toString();
            it->setData(e["id"].toString(), Qt::UserRole);
            it->setData(whole, Qt::UserRole + 1);
            // (what isn't there to choose is shown greyed: a system to come, a file that is missing)
            if (where == "later" || (where == "missing" && !e["default"].toBool()))
                it->setFlags(Qt::NoItemFlags);
            items->appendRow(it);
            widest = qMax(widest, osBox->fontMetrics().horizontalAdvance(whole));
            const bool mine = e["model"].toString() == m["id"].toString();
            if (mine && e["id"].toString() == wantedOs)
                chosen = items->rowCount() - 1;
            if (mine && fallback < 0 && it->isEnabled() && (e["default"].toBool() || head["id"] != m["id"]))
                fallback = items->rowCount() - 1;
        }
        for (int i = 0; fallback < 0 && i < items->rowCount(); i++)
            if (items->item(i)->isEnabled())
                fallback = i;
        osBox->setCurrentIndex(chosen >= 0 ? chosen : qMax(0, fallback));
        osBox->setMinimumWidth(widest + 50);
        osNote->setMinimumWidth(qMax(widest + 50, 420));
        osBox->view()->setMinimumWidth(osBox->view()->sizeHintForColumn(0) + 30);
        int choices = 0;
        for (int i = 0; i < items->rowCount(); i++)
            choices += items->item(i)->isEnabled() ? 1 : 0;
        osBox->setEnabled(choices > 1);
        // the note: where the system comes from, a version nobody has tried, another firmware line
        const QJsonObject e = osEntries.at(qMax(0, osIndex(osBox->currentData(Qt::UserRole).toString()))).toObject();
        const QString where = e["where"].toString();
        QStringList note;
        if (where == "here")
            note << tr("On this computer.");
        else if (where == "download")
            note << fetchWords(m["id"].toString());
        else if (where == "yours")
            note << tr("From your printer's own storage: choose it under Storage.");
        else if (!e["note"].toString().isEmpty())
            note << e["note"].toString().toHtmlEscaped();
        if (e["kind"].toString() == "community" && where == "here")
            note << e["note"].toString().toHtmlEscaped() + ".";
        if (e["tested"].isBool() && !e["tested"].toBool() && !m["tested_version"].toString().isEmpty())
            note << tr("<span style=\"color:%1\">Untested in scribbler:</span> it may not start, or may behave differently from %2, the tested version.")
                        .arg(shell::look().waitText.name(), m["tested_version"].toString().toHtmlEscaped());
        if (head["id"] != m["id"])
            note << tr("The printer is created as the %1.").arg(m["name"].toString().toHtmlEscaped());
        osNote->setText(note.join(" "));
        osNote->setVisible(!osNote->text().isEmpty());
    }

    int osIndex(const QString &id) const
    {
        for (int i = 0; i < osEntries.size(); i++)
            if (osEntries.at(i).toObject()["id"].toString() == id)
                return i;
        return -1;
    }

    // An operating system chosen in the menu: one of another firmware line or variant makes the row that model.
    void chooseOs(const QString &id)
    {
        const int row = models->currentRow();
        const int at = osIndex(id);
        if (row < 0 || row >= list.size() || at < 0)
            return;
        wantedOs = id;
        const QString model = osEntries.at(at).toObject()["model"].toString();
        if (model != list.at(row).toObject()["id"].toString())
            for (const auto &v : std::as_const(all))
                if (v.toObject()["id"].toString() == model)
                    list.replace(row, v);
        pick(row);
    }

    // What create's os= gets: the chosen system's id; empty for the model's default (made as before) or a copy of an image.
    QString chosenOs() const
    {
        const int at = osIndex(osBox->currentData(Qt::UserRole).toString());
        if (!osBox->isEnabled() || at < 0 || osEntries.at(at).toObject()["default"].toBool())
            return QString();
        return osEntries.at(at).toObject()["id"].toString();
    }

    // As high as the choices need, up to what the screen has (then they scroll); never smaller by itself.
    void fit()
    {
        QTimer::singleShot(0, this, [this] {
            const int most = screen() ? screen()->availableGeometry().height() - 60 : 2000;
            const int want = qMin(most, sizeHint().height());
            const int wide = qMax(width(), minimumSizeHint().width());
            if (want > height() || height() > most || wide > width())
                resize(wide, qMax(want, qMin(most, height())));
        });
    }

    // What fetching a model's firmware takes, from its plan (fetch.rs; told without the network): where
    // from and how much. Asked once a model; the words follow when the answer comes.
    QHash<QString, QString> fetchSaid;
    QString fetchWords(const QString &id)
    {
        const QString waiting = tr("Firmware will be downloaded from the maker.");
        if (fetchSaid.contains(id))
            return fetchSaid[id];
        fetchSaid.insert(id, waiting);
        const QByteArray m = id.toUtf8();
        async(this, [m] { return take(nvm_fetch_json(m.constData(), "{\"op\":\"plan\",\"online\":false}", nullptr, nullptr)); }, [this, id, waiting](const QJsonObject &r) {
            if (!r["ok"].toBool())
                return;
            QStringList hosts;
            double bytes = 0;
            bool unknown = false;
            for (const auto &v : r["files"].toArray()) {
                const QJsonObject f = v.toObject();
                if (!f["fetch"].toBool())
                    continue;
                if (!f["host"].toString().isEmpty() && !hosts.contains(f["host"].toString()))
                    hosts << f["host"].toString();
                bytes += f["size"].toDouble();
                unknown |= !f["size"].isDouble();
            }
            const QString said = hosts.isEmpty() ? waiting
                                 : bytes > 0   ? tr("Firmware will be downloaded from %1 (%2%3 MB).").arg(hosts.join(", ")).arg(unknown ? tr("over ") : QString()).arg(qRound(bytes / 1e6))
                                               : tr("Firmware will be downloaded from %1 (size unknown until the download starts).").arg(hosts.join(", "));
            fetchSaid.insert(id, said);
            const int row = models->currentRow();
            if (row >= 0 && row < list.size() && list.at(row).toObject()["id"].toString() == id && about->text().contains(waiting))
                about->setText(about->text().replace(waiting, said));
            if (osNote->text().contains(waiting))
                osNote->setText(osNote->text().replace(waiting, said));
        });
        return waiting;
    }

    static void line(const char *text, void *user)
    {
        auto *self = static_cast<NewPrinterDialog *>(user);
        QString t = QString::fromUtf8(text);
        QMetaObject::invokeMethod(self->log, [self, t] { self->log->appendPlainText(t); }, Qt::QueuedConnection);
    }

    void go()
    {
        if (models->currentRow() < 0 || models->currentRow() >= list.size())
            return;
        if (name->text().trimmed().isEmpty())
            return name->setFocus();
        untested->setEnabled(false);
        const bool own = list.at(models->currentRow()).toObject()["generic"].toBool();
        // the operating system, when it is not the default (os=ID; a generic printer's is one of the images found, or
        // the user's own card image, given as the source)
        const QString os = own ? generic->osId() : chosenOs();
        QByteArray n = name->text().toUtf8(), m = list.at(models->currentRow()).toObject()["id"].toString().toUtf8(),
                   s = (own ? (os.isEmpty() ? generic->image() : QString()) : source->currentData().toString()).toUtf8();
        // what is chosen now: the boot loader, where there is a choice; a generic printer's printer.cfg and firmware
        QJsonObject chosen = own ? generic->options() : QJsonObject();
        if (!os.isEmpty())
            chosen["os"] = os;
        madeOwn = own;
        if (loader->isEnabled() && !loader->currentData().toString().isEmpty())
            chosen["boot"] = loader->currentData().toString();
        // the chips' firmware folder (a printer made from its eMMC)
        if (chips->isVisible() && !chips->currentData().toString().isEmpty() && chips->currentData().toString() != "?")
            chosen["chips"] = chips->currentData().toString();
        // developer access: the adb daemon that comes with this program, and the shell, as the board has them
        if (developer->isEnabled()) {
            chosen["adb"] = developer->isChecked() ? "on" : "off";      // (said either way: a printer made without a word on adb has it)
            QSettings().setValue("preferences/new-printer-adb", developer->isChecked());     // (the next new printer's)
        }
        if (serialShell->isEnabled() && serialShell->isChecked())
            chosen["shell"] = "on";
        developer->setEnabled(false);
        serialShell->setEnabled(false);
        if (skipSetup->isEnabled() && skipSetup->isChecked())
            chosen["skip_setup"] = "on";
        skipSetup->setEnabled(false);
        // the version the serial touch screen is told: said only when it is not the screen program's own
        if (screenRow->isVisible() && screenVersion->currentData().toString() == "off")
            chosen["screen_version"] = "off";
        else if (screenRow->isVisible() && screenVersion->currentData().toString() == "number")
            chosen["screen_version"] = QString::number(screenNumber->value());
        screenVersion->setEnabled(false);
        screenNumber->setEnabled(false);
        const QByteArray o = QJsonDocument(chosen).toJson(QJsonDocument::Compact);
        make->setEnabled(false);
        models->setEnabled(false);
        name->setEnabled(false);
        source->setEnabled(false);
        chips->setEnabled(false);
        osBox->setEnabled(false);
        loader->setEnabled(false);
        dials->setEnabled(false);
        const QByteArray choice = QJsonDocument(dials->choice()).toJson(QJsonDocument::Compact);
        // the dials used: the next new printer's (Preferences)
        if (dials->printPreset() != "custom")
            QSettings().setValue("preferences/new-printer-print", dials->printPreset());
        if (dials->hardwarePreset() != "custom" && !own)      // (a generic printer's was held, not chosen)
            QSettings().setValue(hardwareKey, dials->hardwarePreset());
        log->show();
        bar->show();
        working = true;
        async(this, [this, n, m, s, o, choice] {
                  QJsonObject r = take(nvm_create_with_json(n.constData(), m.constData(), s.constData(), o.constData(), &NewPrinterDialog::line, this));
                  if (r["ok"].toBool()) {
                      // the dials' settings onto it (a unit whose program is missing gets a note)
                      const QJsonObject c = take(nvm_tweaks_choose_json(r["id"].toString().toUtf8().constData(), choice.constData()));
                      r["notes"] = c["ok"].toBool() ? c["notes"] : QJsonArray{c["error"]};
                  }
                  return r;
              },
              [this](const QJsonObject &r) {
                  working = false;
                  bar->hide();
                  buttons->button(QDialogButtonBox::Cancel)->setEnabled(true);
                  if (r["ok"].toBool()) {
                      made = r["id"].toString();
                      QStringList notes;
                      for (const auto &v : r["notes"].toArray())
                          notes << v.toString();
                      if (!notes.isEmpty())
                          QMessageBox::information(this, windowTitle(), tr("The printer was created, but some preset settings could not be applied:\n%1").arg(notes.join("\n")));
                      accept();
                  } else {
                      log->appendPlainText(tr("Failed: %1").arg(r["error"].toString()));
                      untested->setEnabled(true);
                      models->setEnabled(true);
                      chips->setEnabled(true);
                      pick(models->currentRow());      // (the choices, as the model has them)
                      dials->setEnabled(true);
                  }
              });
    }

    void reject() override
    {
        if (!working)
            return QDialog::reject();
        // stopped at its next safe point (a download keeps what it has, to go on from there; the
        // image being written is left): the dialog stays until the work says so
        nvm_cancel();
        buttons->button(QDialogButtonBox::Cancel)->setEnabled(false);
        log->appendPlainText(tr("Stopping…"));
    }

    QListWidget *models;
    QLabel *about, *waitReason;
    GenericFiles *generic;
    QList<QPointer<QWidget>> makerRows;     // the maker's storage, firmware line, boot loader: not a generic printer's
    QLineEdit *name;
    QComboBox *source, *loader, *chips;
    OsCombo *osBox;
    QLabel *osNote;
    QString wantedOs;           // the operating system chosen in the menu (its id; empty: the model's default)
    QJsonArray osEntries;       // the menu's systems, as the model lists them
    QWidget *chipsLabel = nullptr;
    QStringList images;         // whole images in the work folder's "images"
    int sourcesFor = -1;        // what the storage list is filled for: 0 the firmware's, 1 an owner's eMMC

    // The storage list: a new image from the firmware or a copy of an image of the work folder; for a
    // printer made from its owner's eMMC (the Creator 5) a folder of its dumps or an image file instead.
    void fillSources(bool emmc)
    {
        if (sourcesFor == int(emmc))
            return;
        sourcesFor = int(emmc);
        source->clear();
        if (emmc) {
            // (nothing chosen yet: "Create" waits for the printer's eMMC)
            source->addItem(tr("Choose the printer's eMMC:"), QStringLiteral("?"));
            source->addItem(tr("An eMMC image file..."), QStringLiteral("?image"));
            source->addItem(tr("A folder of the printer's eMMC dumps..."), QStringLiteral("?dumps"));
        } else {
            source->addItem(tr("New, from the firmware (factory fresh)"), QString());
        }
        for (const auto &v : images)
            source->addItem(tr("A copy of %1").arg(QFileInfo(v).fileName()), v);
        source->setCurrentIndex(0);
    }
    QPlainTextEdit *log;
    FitScrollArea *scroll;
    QProgressBar *bar;
    QDialogButtonBox *buttons;
    QPushButton *make;
    QCheckBox *untested, *developer, *serialShell, *skipSetup;
    QLabel *developerNote, *skipSetupNote;
    QWidget *screenRow;             // "Screen version": the QIDI Plus 4's touch screen (models.json's model "serial_screen")
    QComboBox *screenVersion;
    QSpinBox *screenNumber;
    QLabel *screenNote;
    QList<QPointer<QWidget>> screenRows;
    QJsonObject screenInfo;         // the chosen model's "serial_screen" ({"version", "version_from", "image_says"}), or empty
    bool wantDeveloper = false;     // as chosen (a model that cannot have it shows it off)
    PresetDials *dials;
    QString dialsModel;
    QString hardwareKey = QStringLiteral("preferences/new-printer-hardware");   // where this model's Hardware dial is kept (newPrinterHardware)
    QJsonArray all, list;       // every model; those shown: for each row, the firmware line that is chosen
    QList<QJsonArray> groups;   // for each row, the printer's firmware lines that are shown
    QString firmwareDir;
    bool named = false, working = false;
};

// Asks for a mod's parameters; the values, or an empty object when cancelled.
static bool askModValues(QWidget *parent, const QJsonObject &mod, const QJsonObject &all, QJsonObject *values)
{
    QDialog d(parent);
    d.setWindowTitle(mod["name"].toString());
    auto *l = new QVBoxLayout(&d);
    auto *text = new QLabel(mod["summary"].toString());
    text->setWordWrap(true);
    text->setMinimumWidth(420);
    l->addWidget(text);
    auto *form = new QFormLayout;
    QList<std::function<void()>> collect;
    for (const auto &v : mod["params"].toArray()) {
        const QJsonObject p = v.toObject();
        const QString key = p["key"].toString(), kind = p["kind"].toString();
        const QJsonValue had = mod["values"].toObject()[key];
        if (kind == "pin") {
            auto *c = new QComboBox;
            const QJsonArray pins = all[p["analogue"].toBool() ? "free_analogue_pins" : "free_pins"].toArray();
            if (had.isString())
                c->addItem(had.toString());
            for (const auto &pin : pins)
                if (pin.toString() != had.toString())
                    c->addItem(pin.toString());
            form->addRow(p["label"].toString(), c);
            collect << [=] { (*values)[key] = c->currentText(); };
        } else if (kind == "int") {
            auto *s = new QSpinBox;
            s->setRange(p["min"].toInt(0), p["max"].toInt(1000));
            s->setValue(had.isUndefined() ? p["default"].toInt() : had.toInt());
            form->addRow(p["label"].toString(), s);
            collect << [=] { (*values)[key] = s->value(); };
        } else {
            auto *c = new QComboBox;
            for (const auto &ch : p["choices"].toArray())
                c->addItem(ch.toString());
            c->setCurrentText(had.isString() ? had.toString() : p["default"].toString());
            form->addRow(p["label"].toString(), c);
            collect << [=] { (*values)[key] = c->currentText(); };
        }
    }
    l->addLayout(form);
    if (!mod["simulated"].toString().isEmpty()) {
        auto *sim = new QLabel(QObject::tr("On the simulated printer: %1").arg(mod["simulated"].toString()));
        sim->setWordWrap(true);
        sim->setEnabled(false);
        l->addWidget(sim);
    }
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
    bb->addButton(mod["installed"].toBool() ? QObject::tr("Change") : QObject::tr("Install"), QDialogButtonBox::AcceptRole);
    QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    l->addWidget(bb);
    if (d.exec() != QDialog::Accepted)
        return false;
    for (const auto &f : collect)
        f();
    return true;
}

// ---------------------------------------------------------------------------------------------
// The launcher's preferences: launcher-wide, kept in its settings (QSettings, "preferences/...")

// Which web interface is "the printer's web page" when a printer has more than one: "mainsail"
// (the default) or "fluidd" first; told to the core, which picks the page (services::web_order).
static QString webUiFirst()
{
    const QString v = QSettings().value("preferences/web-ui-first", "mainsail").toString();
    return v == "fluidd" ? v : QStringLiteral("mainsail");
}

static void applyWebUiFirst()
{
    take(nvm_set_web_ui_json(webUiFirst().toUtf8().constData()));
}

// A small dialog of sections, each a form of settings; a change takes effect at once (the open
// printer windows follow at their next look at the printer) and is kept.
class PreferencesDialog : public QDialog
{
public:
    explicit PreferencesDialog(QWidget *parent) : QDialog(parent)
    {
        setWindowTitle(tr("Preferences"));
        // (the sections scroll where the screen is not high enough for them all: 768 pixels is)
        auto *outer = new QVBoxLayout(this);
        auto *scroll = new FitScrollArea;
        auto *content = new QWidget;
        auto *l = new QVBoxLayout(content);
        l->setContentsMargins(0, 0, 0, 0);

        // light or dark: the desktop's, or a set of the program's own (appearance.h); every open window follows at once
        auto *looks = section(l, tr("Appearance"));
        auto *scheme = new QComboBox;
        scheme->setObjectName("appearance");
        scheme->addItem(tr("Follow the system"), "system");
        scheme->addItem(tr("Light"), "light");
        scheme->addItem(tr("Dark"), "dark");
        appearance::Controller *ap = appearance::Controller::get();
        scheme->setCurrentIndex(qMax(0, scheme->findData(appearance::modeName(ap->mode()))));
        looks->addRow(tr("Colours:"), scheme);
        auto *shown = new QLabel;
        shown->setWordWrap(true);
        shown->setEnabled(false);
        looks->addRow(shown);
        auto say = [shown, ap] {
            QString t = tr("Light and Dark are scribbler's own colours, on every platform. Now: %1.").arg(ap->shownNow());
            if (!ap->oneOffSource().isEmpty())
                t += " " + tr("For this run, as set by %1; saved setting: %2. Choosing here replaces it and is saved.")
                                .arg(ap->oneOffSource(), appearance::modeName(ap->keptMode()));
            shown->setText(t);
        };
        say();
        ap->onApplied = say;
        connect(this, &QObject::destroyed, ap, [ap] { ap->onApplied = nullptr; });
        connect(scheme, &QComboBox::currentIndexChanged, this, [scheme, ap, say] {
            appearance::Mode m = appearance::Mode::System;
            appearance::parseMode(scheme->currentData().toString(), &m);
            ap->choose(m);
            say();
        });

        auto *web = section(l, tr("Printers' web pages"));
        auto *first = new QComboBox;
        first->addItem(tr("Mainsail first, then Fluidd"), "mainsail");
        first->addItem(tr("Fluidd first, then Mainsail"), "fluidd");
        first->setCurrentIndex(qMax(0, first->findData(webUiFirst())));
        web->addRow(tr("Preferred web interface:"), first);
        auto *note = new QLabel(tr("When a printer has both (SimpleAF installs Fluidd and Mainsail), this one is used as the printer's web page: "
                                   "first in its window's Network menu and the link next to its job. The other is still listed."));
        note->setWordWrap(true);
        note->setEnabled(false);
        web->addRow(note);
        connect(first, &QComboBox::currentIndexChanged, this, [first] {
            QSettings().setValue("preferences/web-ui-first", first->currentData().toString());
            applyWebUiFirst();
        });

        // the presets a new printer starts with (the create dialog's dials; the last used)
        auto *fresh = section(l, tr("New printers"));
        const QJsonObject k1c = take(nvm_tweaks_model_json("k1c", "{}"));
        for (const QString dial : {QStringLiteral("print"), QStringLiteral("hardware")}) {
            auto *c = new QComboBox;
            const QJsonObject ps = k1c["presets"].toObject()[dial].toObject();
            for (const auto &k : k1c["presets"].toObject()[dial + "_order"].toArray())
                c->addItem(ps[k.toString()].toObject()["label"].toString(), k.toString());
            c->setCurrentIndex(qMax(0, c->findData(newPrinterPreset(dial))));
            c->setObjectName("preset-" + dial);
            fresh->addRow(dial == "print" ? tr("Print experience:") : tr("Hardware:"), c);
            connect(c, &QComboBox::currentIndexChanged, this, [c, dial] { QSettings().setValue("preferences/new-printer-" + dial, c->currentData().toString()); });
        }
        auto *fdev = new QCheckBox(tr("adb access"));
        fdev->setObjectName("new-printer-developer");
        fdev->setToolTip(tr("New printers get an adb service without password (nocry-adbd on the printer's disk), where the model supports it"));
        fdev->setChecked(newPrinterDeveloper());
        fresh->addRow(fdev);
        connect(fdev, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("preferences/new-printer-adb", on); });
        auto *fnote = new QLabel(tr("The starting dials in the New printer dialog; it remembers the last ones used. Each printer's settings stay editable in its window's Tweaks tab. %1")
                                     .arg(k1c["chips_note"].toString()));
        fnote->setWordWrap(true);
        fnote->setEnabled(false);
        fresh->addRow(fnote);

        // the serial ports in a printer's window: attached when asked, or when their tab is opened
        auto *ports = section(l, tr("Printer windows"));
        auto *autoAttach = new QCheckBox(tr("Attach the Console and Shell tabs when they are opened"));
        autoAttach->setObjectName("terminal-attach-on-open");
        autoAttach->setChecked(QSettings().value("preferences/terminal-attach-on-open", false).toBool());
        ports->addRow(autoAttach);
        auto *pnote = new QLabel(tr("A board's serial port serves one program at a time. When this is off, a tab shows the port's log and takes the port only "
                                    "when you press Attach, so that scribbler console and scripts can use it. Either way, the port is released "
                                    "with Detach and when the printer's window closes."));
        pnote->setWordWrap(true);
        pnote->setEnabled(false);
        ports->addRow(pnote);
        connect(autoAttach, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("preferences/terminal-attach-on-open", on); });

        // the printers' buzzers on this computer's sound card (sound.h): the default of every printer's speaker button
        auto *sounds = section(l, tr("Printer sounds"));
        auto *soundOn = new QCheckBox(tr("Play the printers' beeps on this computer"));
        soundOn->setObjectName("printer-sounds");
        soundOn->setChecked(soundDefaultOn());
        sounds->addRow(soundOn);
        auto *soundVolume = new QSlider(Qt::Horizontal);
        soundVolume->setObjectName("printer-sounds-volume");
        soundVolume->setRange(0, 100);
        soundVolume->setValue(soundDefaultVolume());
        sounds->addRow(tr("Volume"), soundVolume);
        auto *snote = new QLabel(tr("You hear a printer's buzzer while its window is open. The speaker button at the bottom of a printer's window "
                                    "switches that printer only, and has its own volume; printers without their own setting follow this one."));
        snote->setWordWrap(true);
        snote->setEnabled(false);
        sounds->addRow(snote);
        connect(soundOn, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("preferences/printer-sounds", on); });
        connect(soundVolume, &QSlider::valueChanged, this, [](int v) { QSettings().setValue("preferences/printer-sounds-volume", v); });

        // what becomes of the running printers when the launcher quits (quit.h); "Do this every time" in its question sets it too
        auto *quit = section(l, tr("Quitting the launcher"));
        auto *onQuit = new QComboBox;
        onQuit->setObjectName("on-quit");
        onQuit->addItem(tr("Ask"), int(quitting::Choice::Ask));
        onQuit->addItem(tr("Leave them running"), int(quitting::Choice::Leave));
        onQuit->addItem(tr("Stop them"), int(quitting::Choice::Stop));
        onQuit->setCurrentIndex(qMax(0, onQuit->findData(int(quitting::remembered()))));
        quit->addRow(tr("Printers still running:"), onQuit);
        auto *qnote = new QLabel(tr("Only asked when printers are running. If the launcher has to quit without asking - the session ends, or it is told "
                                    "to stop (SIGTERM: a service restart, a kill) - this choice is followed, and with Ask the "
                                    "printers are left running, since losing a print is the worse mistake. Printers left running are back in the list "
                                    "the next time the launcher opens; scribbler stop ID switches one off. With Stop, printers the launcher "
                                    "started are also stopped if the launcher crashes or is killed."));
        qnote->setWordWrap(true);
        qnote->setEnabled(false);
        quit->addRow(qnote);
        connect(onQuit, &QComboBox::currentIndexChanged, this, [onQuit] { quitting::remember(quitting::Choice(onQuit->currentData().toInt())); });

        // a desktop notification when a chip is flashed (flashnote.h); the printer window's line stays either way
        auto *notes = section(l, tr("Notifications"));
        auto *flashed = new QCheckBox(tr("Notify when a chip is flashed"));
        flashed->setObjectName("notify-chip-flashed");
        flashed->setToolTip(tr("A notification each time a printer's chip gets a new program - from the printer's own updater or from scribbler - or a flash stops halfway"));
        flashed->setChecked(flashnote::desktopOn());
        notes->addRow(flashed);
        connect(flashed, &QCheckBox::toggled, this, [](bool on) { flashnote::setDesktopOn(on); });

        l->addStretch(1);
        scroll->setWidget(content);
        outer->addWidget(scroll, 1);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::accept);
        outer->addWidget(bb);
        setMinimumWidth(480);
    }

private:
    // a titled section of the dialog, its settings in a form
    static QFormLayout *section(QVBoxLayout *l, const QString &title)
    {
        auto *box = new QGroupBox(title);
        auto *form = new QFormLayout(box);
        l->addWidget(box);
        return form;
    }
};

// ---------------------------------------------------------------------------------------------
// The manager

class Manager : public QMainWindow
{
public:
    Manager()
    {
        setWindowTitle(tr("scribbler"));
        resize(1040, 680);

        newAct = new QAction(themed("list-add", QStyle::SP_FileDialogNewFolder), tr("&New…"), this);
        newAct->setShortcut(QKeySequence::New);
        newAct->setToolTip(tr("Create a printer"));
        startAct = new QAction(themed("media-playback-start", QStyle::SP_MediaPlay), tr("&Start"), this);
        startAct->setShortcut(QKeySequence(tr("Ctrl+R")));
        showAct = new QAction(themed("video-display", QStyle::SP_ComputerIcon), tr("&Open screen"), this);
        showAct->setShortcut(QKeySequence(tr("Ctrl+O")));
        showAct->setToolTip(tr("Open the printer's window (also while it is off, to set things up for its next start)"));
        offAct = new QAction(themed("system-shutdown", QStyle::SP_MediaStop), tr("Power &off"), this);
        removeAct = new QAction(themed("edit-delete", QStyle::SP_TrashIcon), tr("&Remove…"), this);
        fromAct = new QAction(tr("New from a &snapshot…"), this);
        fromAct->setToolTip(tr("Create a printer from a snapshot: a printer's saved state, such as one that has already done its first start"));
        renameAct = new QAction(tr("Re&name…"), this);
        renameAct->setShortcut(QKeySequence(Qt::Key_F2));
        copyAct = new QAction(tr("&Duplicate…"), this);
        copyAct->setToolTip(tr("Another printer like this one, with a copy of its current storage (the printer must be off)"));
        reportAct = new QAction(themed("document-export", QStyle::SP_DialogSaveButton), tr("&Export printer report…"), this);
        reportAct->setToolTip(tr("A zip file for a bug report: versions, hardware file, settings, logs, chips and crash reports; private details removed, and you see every file first"));
        connect(reportAct, &QAction::triggered, this, [this] { exportReport(current); });
        snapAct = new QAction(tr("&Take a snapshot…"), this);
        snapAct->setToolTip(tr("Save this printer's state under a name, to create printers from later (the printer must be off)"));
        connect(fromAct, &QAction::triggered, this, [this] { newFromSnapshot(); });
        connect(renameAct, &QAction::triggered, this, [this] { renamePrinter(); });
        connect(copyAct, &QAction::triggered, this, [this] { duplicatePrinter(); });
        connect(snapAct, &QAction::triggered, this, [this] { takeSnapshot(); });
        connect(newAct, &QAction::triggered, this, [this] { newPrinter(); });
        // (the line at the bottom is there only while it says something: a copy being made, a snapshot taken)
        statusBar()->setSizeGripEnabled(false);
        statusBar()->hide();
        connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString &m) { statusBar()->setVisible(!m.isEmpty()); });
        connect(startAct, &QAction::triggered, this, [this] { start(); });
        connect(showAct, &QAction::triggered, this, [this] { openWindow(current); });
        connect(offAct, &QAction::triggered, this, [this] { powerOff(); });
        connect(removeAct, &QAction::triggered, this, [this] { removePrinter(); });

        auto *file = menuBar()->addMenu(tr("&File"));
        file->addAction(newAct);
        file->addAction(fromAct);
        // the first-run wizard (wizard.h), also when there are printers
        connect(file->addAction(tr("Set up a printer…")), &QAction::triggered, this, [this] { wiz->begin(); });
        connect(file->addAction(tr("Check your computer…")), &QAction::triggered, this, [this] { wiz->begin(true); });
        connect(file->addAction(tr("Open the folder with the printers")), &QAction::triggered, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(work + "/machines")); });
        file->addSeparator();
        auto *prefs = file->addAction(themed("preferences-system", QStyle::SP_FileDialogDetailedView), tr("&Preferences…"));
        prefs->setShortcut(QKeySequence::Preferences);
        prefs->setMenuRole(QAction::PreferencesRole);      // (macOS: in the application menu)
        connect(prefs, &QAction::triggered, this, [this] {
            PreferencesDialog d(this);
            d.exec();
        });
        file->addSeparator();
        auto *quit = file->addAction(tr("&Quit"));
        quit->setShortcut(QKeySequence::Quit);
        quit->setMenuRole(QAction::QuitRole);
        connect(quit, &QAction::triggered, this, &QWidget::close);
        auto *pm = menuBar()->addMenu(tr("&Printer"));
        pm->addActions({startAct, showAct, offAct});
        pm->addSeparator();
        pm->addActions({renameAct, copyAct, snapAct});
        pm->addSeparator();
        // copies of a golden printer, calibrated three ways, the same moves recorded (shaperab.h)
        auto *abAct = pm->addAction(tr("&Compare input shapers (A/B)…"));
        abAct->setToolTip(tr("Compares no shaping with Klipper's calibration (and your own) on copies of a golden printer: how much the head rings after each move"));
        connect(abAct, &QAction::triggered, this, [this] { ShaperAbDialog::open(current, [this](const QString &other) { openWindow(other); }); });
        pm->addSeparator();
        pm->addAction(reportAct);
        pm->addSeparator();
        pm->addAction(removeAct);
        // the list's order
        auto *sortMenu = new QMenu(tr("S&ort the list by"), this);
        auto *sorts = new QActionGroup(this);
        const QString sortNow = QSettings().value("manager/sort", "name").toString();
        for (const auto &o : {qMakePair(QStringLiteral("name"), tr("Name")), qMakePair(QStringLiteral("used"), tr("Last started"))}) {
            QAction *a = sortMenu->addAction(o.second);
            a->setCheckable(true);
            a->setChecked(o.first == sortNow);
            sorts->addAction(a);
            const QString key = o.first;
            connect(a, &QAction::triggered, this, [this, key] {
                QSettings().setValue("manager/sort", key);
                side->sortBy = key;
                refreshList();
            });
        }
        pm->addSeparator();
        pm->addMenu(sortMenu);
        auto *help = menuBar()->addMenu(tr("&Help"));
        auto *aboutAct = help->addAction(tr("&About scribbler"));
        aboutAct->setMenuRole(QAction::AboutRole);
        connect(aboutAct, &QAction::triggered, this, [this] {
            QMessageBox::about(this, tr("About scribbler"),
                               tr("<h3>scribbler %1</h3><p>Emulated 3D printers (Creality, Sovol, Snapmaker, FlashForge): the board with its screen and Klipper, the printer's microcontrollers running their maker's own firmware, and a simulated machine for them to move.</p>"
                                  "<p>The emulators are QEMU with this project's machines. Printers are stored in<br>%2</p>"
                                  "<p>Named after Tom Stanton's description of a 3D printer scribbling one layer and moving up; called nocry-vm until December 2026.</p>"
                                  "<p>GPL-2.0-or-later. Not affiliated with Creality or any other maker.</p>")
                                   .arg(QApplication::applicationVersion(), work.toHtmlEscaped()));
        });
        // how exact this computer's waits are and what the emulators make of them, measured from here (timing.h)
        connect(help->addAction(tr("Measure this computer's &timing…")), &QAction::triggered, this, [this] {
            auto *d = new TimingDialog(this);
            d->setAttribute(Qt::WA_DeleteOnClose);
            d->show();
        });

        auto *split = new QSplitter;
        // the left side: a field to find a printer, New, the printers under Running and Off (shell.h)
        side = new shell::PrinterSide(newAct);
        side->sortBy = sortNow == "used" ? sortNow : QStringLiteral("name");
        list = side->list;
        filter = side->filter;
        auto *find = new QShortcut(QKeySequence::Find, this);
        connect(find, &QShortcut::activated, this, [this] {
            // (in a log: its own field; else the list's)
            QLineEdit *field = logFind && shell::inner(tabs->currentWidget()) == logText->parentWidget() && stack->currentIndex() == 1 ? logFind : filter;
            field->setFocus();
            field->selectAll();
        });
        split->addWidget(side);
        // the keyboard on the list: Enter starts the printer or shows its window, Delete asks to remove it
        for (int key : {int(Qt::Key_Return), int(Qt::Key_Enter)}) {
            auto *k = new QShortcut(QKeySequence(key), list);
            k->setContext(Qt::WidgetShortcut);
            connect(k, &QShortcut::activated, this, [this] { runningNow ? (void)openWindow(current) : start(); });
        }
        auto *del = new QShortcut(QKeySequence(Qt::Key_Delete), list);
        del->setContext(Qt::WidgetShortcut);
        connect(del, &QShortcut::activated, this, [this] { if (removeAct->isEnabled()) removePrinter(); });
        // ... and a right click on it: the toolbar's actions
        auto *sep = new QAction(this);
        sep->setSeparator(true);
        auto *sep2 = new QAction(this), *sep3 = new QAction(this), *sep4 = new QAction(this);
        sep2->setSeparator(true);
        sep3->setSeparator(true);
        sep4->setSeparator(true);
        list->addActions({startAct, showAct, offAct, sep, renameAct, copyAct, snapAct, sep2, reportAct, sep4, removeAct, sep3, sortMenu->menuAction()});
        list->setContextMenuPolicy(Qt::ActionsContextMenu);
        stack = new QStackedWidget;
        // no printer marked (none yet), or the wizard asked for: the first-run wizard (wizard.h)
        wiz = new wizard::Page;
        wiz->onActive = [this](bool on) {
            wizardUp = on;
            stack->setCurrentIndex(on || current.isEmpty() ? 0 : 1);
        };
        wiz->onNewPrinter = [this] { newAct->trigger(); };
        wiz->onFromSnapshot = [this] { fromAct->trigger(); };
        wiz->openWindow = [this](const QString &id) { openWindow(id); };
        wiz->selectPrinter = [this](const QString &id) {
            wanted = id;
            refreshList();
        };
        wiz->startPrinter = [this](const QString &id) {
            wizardUp = false;
            markPrinter(id);
            start();
        };
        wiz->exportReport = [this](const QString &id) { exportReport(id); };
        stack->addWidget(wiz);
        // the marked printer: its header with what can be done with it, and the tabs under it
        header = new shell::PrinterHeader(startAct, showAct, offAct);
        tabs = new QTabWidget;
        shell::styleTabs(tabs);
        auto *printerSide = new QWidget;
        auto *psl = new QVBoxLayout(printerSide);
        psl->setContentsMargins(0, 0, 0, 0);
        psl->setSpacing(0);
        psl->addWidget(header);
        psl->addWidget(tabs, 1);
        stack->addWidget(printerSide);
        split->addWidget(stack);
        split->setStretchFactor(1, 1);
        split->setHandleWidth(1);
        split->setChildrenCollapsible(false);
        split->setSizes({270, 800});
        setCentralWidget(split);

        buildOverview();
        buildScreen();
        buildHardware();
        buildSettings();
        buildFiles();
        buildLogs();
        buildMods();
        // behind the header's "···": what is not asked for every day
        header->menu->addAction(showAct);
        // (a printer with its own hardware file has no mods: what they add are ordinary parts on its Hardware page)
        QAction *modsAct = header->menu->addAction(tr("&Mods…"));
        connect(modsAct, &QAction::triggered, this, [this] { openMods(); });
        connect(header->menu, &QMenu::aboutToShow, this, [this, modsAct] { modsAct->setVisible(!(hwPage && hwPage->onHardwareFile())); });
        connect(header->menu->addAction(tr("Open its &folder")), &QAction::triggered, this, [this] {
            if (!status["dir"].toString().isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(status["dir"].toString()));
        });
        header->menu->addAction(reportAct);
        header->menu->addSeparator();
        header->menu->addAction(removeAct);

        connect(list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *it) {
            wizardUp = false;       // (a printer marked by hand: the wizard steps aside; File menu brings it back)
            select(it ? it->data(Qt::UserRole).toString() : QString());
        });
        connect(list, &QListWidget::itemClicked, this, [this] {
            if (wizardUp) {
                wizardUp = false;
                select(current);
            }
        });
        connect(list, &QListWidget::itemDoubleClicked, this, [this] {
            if (runningNow)
                openWindow(current);
            else
                start();
        });
        connect(tabs, &QTabWidget::currentChanged, this, [this] { loadTab(); });

        work = take(nvm_about_json())["work"].toString();
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this] { refreshList(); refreshStatus(); refreshJob(); refreshOthers(); });
        t->start(1500);
        refreshList();
        select(QString());
        restoreGeometry(QSettings().value("manager/geometry").toByteArray());
    }

    void selectId(const QString &id) { wanted = id; refreshList(); }
    void openUpdateSheet() { overview->onUpdateWhat(); }
    void showTab(int i) { tabs->setCurrentIndex(i); }
    void showTab(const QString &name)       // (by its name, whatever the tabs' order)
    {
        for (int i = 0; i < tabs->count(); i++)
            if (!tabs->tabText(i).compare(name, Qt::CaseInsensitive))
                tabs->setCurrentIndex(i);
    }
    void playFromSnapshot(const QString &grab) { newFromSnapshot(grab); }
    void playSort(const QString &by) { side->sortBy = by; refreshList(); }
    void playSettings(const QString &what, const QString &arg) { settingsPage->play(what, arg); }
    void playHardware(const QString &what, const QString &arg) { hwPage->play(what, arg); }
    void startSelected() { start(); }
    void powerOffSelected() { offAct->trigger(); }      // (the tests' hook)
    PrinterWindow *windowOf(const QString &id) { return windows.value(id); }

    PrinterWindow *openWindow(const QString &id)
    {
        if (id.isEmpty())
            return nullptr;
        PrinterWindow *w = windows.value(id);
        if (!w) {
            w = new PrinterWindow(id, [this] { refreshList(); });
            w->openSettings = [this, id] { showSettingsOf(id); };
            w->openHardware = [this, id] { showHardwareOf(id); };
            w->openPrinter = [this](const QString &other) { openWindow(other); };
            windows.insert(id, w);
        }
        w->show();
        w->raise();
        w->activateWindow();
        return w;
    }

    // A printer's Settings page: the manager's tab for it; where the manager's window is not
    // shown (a window opened alone, --view), the page in a window of its own
    void showSettingsOf(const QString &id)
    {
        if (!isVisible()) {
            auto *d = new QDialog(windows.value(id));
            d->setAttribute(Qt::WA_DeleteOnClose);
            d->setWindowTitle(tr("Settings"));
            auto *l = new QVBoxLayout(d);
            l->setContentsMargins(0, 0, 0, 0);
            auto *page = new SettingsPage;
            l->addWidget(page);
            d->resize(900, 640);
            d->show();
            page->setPrinter(id);
            return;
        }
        selectId(id);
        showTab(tr("Settings"));
        showNormal();
        raise();
        activateWindow();
    }

    // A printer's Hardware page (its parts, and how each chip runs): the manager's tab for it;
    // where the manager's window is not shown, the page in a window of its own
    void showHardwareOf(const QString &id)
    {
        if (!isVisible()) {
            auto *d = new QDialog(windows.value(id));
            d->setAttribute(Qt::WA_DeleteOnClose);
            d->setWindowTitle(tr("Hardware"));
            auto *l = new QVBoxLayout(d);
            auto *page = new HardwarePage;
            l->addWidget(page);
            d->resize(1040, 660);
            d->show();
            page->load(id);
            return;
        }
        selectId(id);
        showTab(tr("Hardware"));
        showNormal();
        raise();
        activateWindow();
    }

    // Close (hide) the printer's window without stopping the printer: the window is kept, so
    // openWindow shows it again. Closed quietly, as removePrinter does, so no "still running"
    // question pops up for a script; the printer goes on running either way.
    void closeWindow(const QString &id)
    {
        if (PrinterWindow *w = windows.value(id)) {
            const bool wasQuiet = w->quiet;
            w->quiet = true;
            w->close();
            w->quiet = wasQuiet;
        }
    }

protected:
    // Shift+Enter in the log's find field: the place before
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == logFind && e->type() == QEvent::KeyPress) {
            auto *k = static_cast<QKeyEvent *>(e);
            if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && (k->modifiers() & Qt::ShiftModifier)) {
                findInLog(-1);
                return true;
            }
        }
        return QMainWindow::eventFilter(o, e);
    }

    void closeEvent(QCloseEvent *e) override
    {
        QSettings().setValue("manager/geometry", saveGeometry());
        if (!settleQuit(QString()))
            return e->ignore();
        for (PrinterWindow *w : std::as_const(windows)) {
            w->quiet = true;
            w->close();
        }
        e->accept();
        QApplication::quit();
    }

public:
    // What becomes of the running printers as the launcher quits (quit.h). `unattended`: why it
    // ends with nobody to ask (a signal, the session's end) - the kept choice is followed, and
    // with none they are left running; empty: a person closed it - asked, unless a choice is kept.
    // false: the person cancelled.
    bool settleQuit(const QString &unattended)
    {
        if (quiet || quitSettled)
            return true;
        const QList<quitting::Printer> on = quitting::runningNow();
        quitting::Choice c = unattended.isEmpty() ? quitting::remembered() : quitting::unattended();
        if (!on.isEmpty() && c == quitting::Choice::Ask) {
            quitting::QuitDialog d(on, this);
            if (d.exec() != QDialog::Accepted)
                return false;
            c = d.choice();
            if (d.everyTime())
                quitting::remember(c);
        }
        quitSettled = true;
        // (said however it ends - a launcher closed from its window used to end without a word in its log)
        const QString how = unattended.isEmpty() ? QStringLiteral("closed from its window") : QStringLiteral("ending (%1)").arg(unattended);
        fprintf(stderr, "scribbler: %s: launcher %s with %d printer(s) running: %s\n", qPrintable(QDateTime::currentDateTime().toString(Qt::ISODate)),
                qPrintable(how), int(on.size()),
                on.isEmpty() ? "nothing to do"
                : c == quitting::Choice::Stop ? (unattended.isEmpty() ? "stopping them" : "stopping them, as Preferences say")
                                              : "leaving them running");
        if (!on.isEmpty() && c == quitting::Choice::Stop)
            // (unattended: within a service manager's patience - systemd's is 10 s for a desktop's app; the stops go on in the runs)
            quitting::stopAll(on, unattended.isEmpty() ? 60000 : 7000, unattended.isEmpty() ? this : nullptr);
        else
            nvm_keep_running();
        return true;
    }

    bool quiet = false;

    // The launcher ends with nobody to ask (SIGTERM / SIGINT / SIGHUP, the session's end): no question
    void endUnattended(const QString &why)
    {
        settleQuit(why);
        close();
        QApplication::quit();
    }

    // A test run of the real wizard (wizard::Page::drive): SCRIBBLER_WIZARD_PLAY, SCRIBBLER_WIZARD_SHOTS
    void wizardDrive(const QString &script, const QString &shots) { wiz->drive(script, shots); }

    // For the selftest: the wizard in front, at SCENE STATE (wizard::Page::play, from SCRIBBLER_WIZARD_FIXTURE)
    void wizardPlay(const QString &scene, const QString &state)
    {
        wizardUp = scene != "welcome";
        stack->setCurrentIndex(0);
        wiz->play(scene, state);
    }

private:
    void refreshList()
    {
        if (listBusy)
            return;
        listBusy = true;
        async(this, [] {
            QJsonObject r = take(nvm_machines_json());
            r["jobs"] = take(nvm_wizard_json("{\"op\":\"jobs\"}"))["jobs"];       // (golden printers being made: wizard.h)
            return r; }, [this](const QJsonObject &r) {
            listBusy = false;
            QJsonArray ms = r["machines"].toArray();
            // being made, and those that stopped in the last two days
            side->jobs = QJsonArray();
            for (const auto &j : r["jobs"].toArray())
                if (j.toObject()["state"].toString() == "making" || QDateTime::currentSecsSinceEpoch() - qint64(j.toObject()["began"].toDouble()) < 2 * 24 * 3600)
                    side->jobs.append(j);
            if (!crashFixture().isEmpty())      // (the self-test's pictures: every printer runs, with the fixture's crash)
                for (qsizetype n = 0; n < ms.size(); n++) {
                    QJsonObject m = ms[n].toObject(), c = crashFixture()["chip_crash"].toObject();
                    m["running"] = true;
                    if (!c.isEmpty())
                        m["chip_crash"] = c;
                    m.remove(QStringLiteral("chip_alert"));
                    ms[n] = m;
                }
            notifyCrashes(ms);
            if (!quiet)     // a chip flashed: one notification each (flashnote.h)
                flashnote::notifyNew(ms, launcherStart, flashNotified, [this](const QString &id) { if (PrinterWindow *w = openWindow(id)) { w->showNormal(); w->raise(); w->activateWindow(); } }, this);
            QString keep = wanted.isEmpty() ? current : wanted;
            wanted.clear();
            // (the rows, running printers first: shell.h)
            runningCount = side->setMachines(ms, starting ? startingId : QString(), keep);
            const int row = list->currentRow();
            const QString id = side->currentId();
            if (id != current)
                select(id);
            else if (row >= 0)
                setRunning(list->item(row)->data(Qt::UserRole + 1).toBool());
        });
    }

    // The filter over the list: rows without the text are hidden (the marked printer stays marked)
    void applyFilter()
    {
        side->applyFilter();
    }

    void setRunning(bool on)
    {
        bool had = runningNow;
        runningNow = on;
        bool some = !current.isEmpty();
        startAct->setEnabled(some && !on && !starting);
        showAct->setEnabled(some);      // (also while off: USB sticks, probes, chips and tweaks "for its next start" are in that window)
        offAct->setEnabled(some && on);
        removeAct->setEnabled(some && !on);
        renameAct->setEnabled(some);
        copyAct->setEnabled(some && !on);
        snapAct->setEnabled(some && !on);
        reportAct->setEnabled(some);        // (while it runs, or from what its last run left)
        if (had != on) {
            refreshStatus();
            loadTab();
        }
    }

    void select(const QString &id)
    {
        current = id;
        stack->setCurrentIndex(id.isEmpty() || wizardUp ? 0 : 1);
        delete inTab;
        inTab = nullptr;
        delete filesPanes;
        filesPanes = nullptr;
        status = QJsonObject();
        job = QJsonObject();
        loaded.clear();
        showOverview();
        if (modsDialog && modsDialog->isVisible())
            modsDialog->close();
        // (the Mods page: nothing of the printer marked before stays to be read)
        modsData = QJsonObject();
        modTree->clear();
        modText->clear();
        modNote->clear();
        showMod();
        QListWidgetItem *it = list->currentItem();
        runningNow = !it || !it->data(Qt::UserRole + 1).toBool();     // force setRunning to see a change
        setRunning(it && it->data(Qt::UserRole + 1).toBool());
    }

    void refreshStatus()
    {
        if (current.isEmpty() || statusBusy)
            return;
        statusBusy = true;
        QByteArray i = current.toUtf8();
        QString asked = current;
        async(this, [i] { return take(nvm_status_json(i.constData())); }, [this, asked](const QJsonObject &s) {
            statusBusy = false;
            if (asked == current && s["ok"].toBool()) {
                status = withFixture(s);
                // a chip crashed or runs again: the Logs tab's note and view say it at once
                const QJsonObject c = status["running"].toBool() ? status.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
                const QString seen = c["over"].isNull() ? c["chip"].toString() + QString::number(c["since"].toDouble()) : QString();
                if (seen != crashSeen) {
                    crashSeen = seen;
                    if (loaded.contains("logs")) {
                        readWrong();
                        readLog();
                    }
                }
                showOverview();
            }
        });
    }

    // What the printer's own services say of its job, for the header, its row and the Overview
    void refreshJob()
    {
        const bool ask = runningNow && !status["services"].toObject()["job"].toString().isEmpty();
        if (!ask && !job.isEmpty()) {
            job = QJsonObject();
            showOverview();
        }
        if (!ask || jobBusy || !isVisible() || isMinimized())
            return;
        jobBusy = true;
        QByteArray i = current.toUtf8();
        QString asked = current;
        async(this, [i] { return take(nvm_lan_json(i.constData(), "status", "")); }, [this, asked](const QJsonObject &r) {
            jobBusy = false;
            if (asked != current)
                return;
            job = r["ok"].toBool() ? r["job"].toObject() : QJsonObject();
            showOverview();
        });
    }

    // What the other running printers are doing, for their rows ("ready", "printing 42 %"): one
    // of them asked at each look, in turn (the marked one is asked by refreshStatus and refreshJob)
    void refreshOthers()
    {
        if (othersBusy || !isVisible() || isMinimized())
            return;
        QStringList ids = side->runningIds();
        ids.removeAll(current);
        if (ids.isEmpty())
            return;
        const QString id = ids[othersAt++ % ids.size()];
        othersBusy = true;
        const QByteArray i = id.toUtf8();
        async(this, [i] {
            const QJsonObject s = take(nvm_status_json(i.constData()));
            const bool ask = s["running"].toBool() && !s["services"].toObject()["job"].toString().isEmpty();
            const QJsonObject j = ask ? take(nvm_lan_json(i.constData(), "status", "")) : QJsonObject();
            return QJsonObject{{"status", s}, {"job", j["ok"].toBool() ? j["job"] : QJsonValue()}};
        }, [this, id](const QJsonObject &r) {
            othersBusy = false;
            const QJsonObject s = r["status"].toObject();
            if (s["ok"].toBool() && id != current)
                side->say(id, shell::describe(withFixture(s), r["job"].toObject(), false));
        });
    }

    // ---- A chip crashed

    // One desktop notification for each crash the list shows that came after this launcher started (notify.h);
    // the window's taskbar or Dock entry asks for attention too. Not from a --view window or the self-test.
    void notifyCrashes(const QJsonArray &ms)
    {
        if (quiet)
            return;
        for (const QJsonValue &v : ms) {
            const QJsonObject m = v.toObject(), c = m["chip_crash"].toObject();
            if (!m["running"].toBool() || c.isEmpty())
                continue;
            const QString id = m["id"].toString(), chip = c["klipper_name"].toString(c["chip"].toString());
            const QString key = QStringLiteral("%1|%2|%3|%4").arg(id, chip, c["kind"].toString()).arg(c["since"].toDouble(), 0, 'f', 3);
            if (notified.contains(key))
                continue;
            notified.insert(key);
            if (c["since"].toDouble() < launcherStart)
                continue;       // (it was there before this launcher: the red row says it)
            const bool loop = c["kind"].toString() == "loop";
            const QString name = m["name"].toString(id);
            // (Klipper's part only where Klipper is what runs on the printer: not on a system of the user's own without it)
            const bool klipper = c["klipper_runs"].toBool(true);
            const QString body = loop ? (klipper ? tr("%1: chip \"%2\" keeps resetting - %3. Klipper can't reach it.") : tr("%1: chip \"%2\" keeps resetting - %3.")).arg(name, chip, c["words"].toString(c["short"].toString()))
                                      : (klipper ? tr("%1: chip \"%2\" locked up - %3. Klipper has lost it.") : tr("%1: chip \"%2\" locked up - %3.")).arg(name, chip, c["words"].toString());
            notify::desktopNotify(loop ? tr("A chip keeps resetting") : tr("A chip crashed"), body, [this, id] {
                if (PrinterWindow *w = openWindow(id)) {
                    w->showNormal();
                    w->raise();
                    w->activateWindow();
                }
            }, this);
        }
    }

    // a file in the marked printer's folder ("crash-reports/...txt"), opened as the desktop opens it
    void openInFolderOf(const QString &file)
    {
        if (!status["dir"].toString().isEmpty() && !file.isEmpty())
            QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(status["dir"].toString()).filePath(file)));
    }

    // Export printer report (report.h), of a printer; what was saved on the launcher's line
    void exportReport(const QString &id)
    {
        if (id.isEmpty())
            return;
        ReportDialog::showFor(id, id == current ? currentName : id, this, [this](const QString &said, const QString &) { statusBar()->showMessage(said, 30000); });
    }

    // ---- Overview

    void buildOverview()
    {
        overview = new OverviewPage;
        overview->onHardware = [this] { showTab(tr("Hardware")); };
        overview->onDiffers = [this] { showTab(tr("Settings")); };
        // (Klipper's log is in the printer's own window)
        overview->onLog = [this] { if (PrinterWindow *w = openWindow(current)) w->showPage("klipper"); };
        overview->onOpen = [this] { openWindow(current); };
        overview->onReport = [this](const QString &file) { openInFolderOf(file); };
        // the hardware update (overview.h's note, hwsheets.h's "What changes"; the core's update.rs)
        overview->onUpdateWhat = [this] {
            const QJsonObject plan = status["hardware_file"].toObject()["update"].toObject();
            const hwk::UpdateChoice c = hwk::updateSheet(this, currentName.isEmpty() ? current : currentName, plan, runningNow);
            if (c.answer == 1)
                hwUpdate(QJsonObject{{"op", "update"}, {"path", ""}}, c.take);
            else if (c.answer == 2)
                hwUpdate(QJsonObject{{"op", "update-not-now"}});
        };
        overview->onUpdate = [this] { hwUpdate(QJsonObject{{"op", "update"}, {"path", ""}}); };
        overview->onUpdateLater = [this] { hwUpdate(QJsonObject{{"op", "update-not-now"}}); };
        overview->onUpdateUndo = [this] { hwUpdate(QJsonObject{{"op", "update-undo"}}); };
        tabs->addTab(overview, tr("Overview"));
    }

    // One step of the hardware update on the marked printer, then the paths the user chose to take over his own values
    void hwUpdate(const QJsonObject &op, const QStringList &paths = QStringList())
    {
        if (current.isEmpty())
            return;
        const QByteArray i = current.toUtf8();
        const QByteArray o = QJsonDocument(op).toJson(QJsonDocument::Compact);
        QList<QByteArray> more;
        for (const QString &p : paths)
            more << QJsonDocument(QJsonObject{{"op", "update"}, {"path", p}}).toJson(QJsonDocument::Compact);
        async(this, [i, o, more] {
            QJsonObject r = take(nvm_hw_do_json(i.constData(), o.constData()));
            for (const QByteArray &m : more) {
                if (!r["ok"].toBool(true))
                    break;
                const QJsonObject r2 = take(nvm_hw_do_json(i.constData(), m.constData()));
                if (!r2["ok"].toBool(true))
                    r = r2;
            }
            return r; }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool(true)) {
                QMessageBox::warning(this, tr("Hardware update"), r["error"].toString());
            } else {
                const QJsonArray lines = r["lines"].toArray();
                if (!lines.isEmpty())
                    statusBar()->showMessage(lines[0].toString(), 8000);
            }
            refreshStatus();
            refreshList();
            loadTab();
        });
    }

    // the header, the marked row's second line and the Overview page, from the status and the job
    void showOverview()
    {
        const QJsonObject s = status;
        if (!s.isEmpty())
            currentName = s["name"].toString();
        const QListWidgetItem *it = list->currentItem();
        const bool on = s.isEmpty() ? it && it->data(Qt::UserRole + 1).toBool() : s["running"].toBool();
        QJsonObject known = s;
        if (s.isEmpty())
            known["running"] = on;
        const shell::State st = shell::describe(known, job, starting && current == startingId);
        const QString name = s.isEmpty() ? (it ? it->data(shell::NameRole).toString() : QString()) : s["name"].toString();
        const QString model = s.isEmpty() ? (it ? it->data(shell::ModelRole).toString() : QString()) : s["model_name"].toString();
        const QString firmware = s["firmware"].toString();
        header->show(name, st, firmware.isEmpty() ? model : QStringLiteral("%1 · %2").arg(model, shell::firmwareShort(firmware)),
                     firmware.isEmpty() ? model : QStringLiteral("%1 · %2").arg(model, firmware));
        if (!s.isEmpty())
            side->say(current, st);
        overview->show(s, st);
    }

    // ---- Screen

    // The printer's screen as in its own window, with what can be done at the printer and its
    // logs: that window's own views (PrinterWindow, embedded), made while the tab is in front
    void buildScreen()
    {
        screenPage = new QWidget;
        auto *l = new QVBoxLayout(screenPage);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(0);
        previewHolder = new QVBoxLayout;
        l->addLayout(previewHolder, 1);
        auto *row = new QHBoxLayout;
        row->setContentsMargins(12, 4, 12, 6);
        auto *lead = new shell::OneLine(tr("The mouse acts as your finger on the screen. Files, USB sticks, the 3D view, the graphs and the bed are in the printer's own window."));
        lead->setColor(shell::look().softer);
        row->addWidget(lead, 1);
        auto *own = new QPushButton(tr("Open its window"));
        connect(own, &QPushButton::clicked, showAct, &QAction::trigger);
        row->addWidget(own);
        l->addLayout(row);
        tabs->addTab(screenPage, tr("Screen"));
    }

    // ---- Hardware

    // the printer's hardware (hardware.h): boards, chips with how each runs, parts and their values, edited in
    // its own hardware file; a printer that follows its printer.cfg: read only, and made editable from there
    void buildHardware()
    {
        hwPage = new HardwarePage;
        hwPage->onChanged = [this] { refreshStatus(); };
        hwPage->onRestart = [this] { restartCurrent(); };
        hwPage->onChipDetails = [this](const QString &chipName) {
            if (PrinterWindow *w = openWindow(current))
                w->showChip(chipName);
        };
        tabs->addTab(shell::framed(hwPage), tr("Hardware"));
    }

    // ---- Mods

    void buildMods()
    {
        auto *page = new QWidget;
        auto *l = new QVBoxLayout(page);
        auto *lead = new QLabel(tr("A mod is a part on a free pin plus the lines in printer.cfg that tell Klipper about it, as on a real printer. Without mods, the printer is as it left the factory."));
        lead->setWordWrap(true);
        l->addWidget(lead);
        auto *split = new QSplitter;
        modTree = new QTreeWidget;
        modTree->setHeaderLabels({tr("Part"), tr("State")});
        modTree->setRootIsDecorated(false);
        modTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        split->addWidget(modTree);
        auto *side = new QWidget;
        auto *sl = new QVBoxLayout(side);
        modText = new QLabel;
        modText->setWordWrap(true);
        modText->setAlignment(Qt::AlignTop);
        modText->setTextFormat(Qt::RichText);
        sl->addWidget(modText, 1);
        auto *row = new QHBoxLayout;
        modFit = new QPushButton(tr("Install…"));
        modRemove = new QPushButton(tr("Remove"));
        row->addWidget(modFit);
        row->addWidget(modRemove);
        row->addStretch(1);
        sl->addLayout(row);
        split->addWidget(side);
        split->setSizes({380, 420});
        l->addWidget(split, 1);
        modNote = new QLabel;
        modNote->setWordWrap(true);
        l->addWidget(modNote);
        connect(modTree, &QTreeWidget::currentItemChanged, this, [this] { showMod(); });
        connect(modFit, &QPushButton::clicked, this, [this] { setMod(true); });
        connect(modRemove, &QPushButton::clicked, this, [this] { setMod(false); });
        modsPage = page;        // (not a tab any more: behind the header's "···" until Hardware has all of it)
    }

    void loadMods()
    {
        QByteArray i = current.toUtf8();
        QString asked = current;
        async(this, [i] { return take(nvm_mods_json(i.constData())); }, [this, asked](const QJsonObject &r) { if (asked == current) showMods(r); });
    }

    void openMods()
    {
        if (current.isEmpty())
            return;
        if (!modsDialog) {
            modsDialog = new QDialog(this);
            auto *l = new QVBoxLayout(modsDialog);
            l->addWidget(modsPage);
            auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
            connect(close, &QDialogButtonBox::rejected, modsDialog, &QDialog::close);
            l->addWidget(close);
            modsDialog->resize(820, 520);
        }
        modsDialog->setWindowTitle(tr("Mods of \"%1\"").arg(currentName));
        loadMods();
        modsDialog->show();
        modsDialog->raise();
    }

    void showMods(const QJsonObject &r)
    {
        modsData = r;
        QString keep = modTree->currentItem() ? modTree->currentItem()->data(0, Qt::UserRole).toString() : QString();
        modTree->clear();
        QHash<QString, QTreeWidgetItem *> groups;
        QTreeWidgetItem *sel = nullptr;
        for (const auto &v : r["mods"].toArray()) {
            const QJsonObject m = v.toObject();
            QTreeWidgetItem *&g = groups[m["group"].toString()];
            if (!g) {
                g = new QTreeWidgetItem(modTree, {m["group"].toString()});
                QFont f = g->font(0);
                f.setBold(true);
                g->setFont(0, f);
                g->setFlags(Qt::ItemIsEnabled);
                g->setFirstColumnSpanned(true);
            }
            auto *it = new QTreeWidgetItem(g, {m["name"].toString(), m["installed"].toBool() ? tr("Installed") : m["available"].toBool() ? QString() : tr("Not yet")});
            it->setData(0, Qt::UserRole, m["id"].toString());
            if (!m["available"].toBool())
                it->setForeground(0, palette().placeholderText());
            if (m["id"].toString() == keep || (!sel && keep.isEmpty()))
                sel = it;
        }
        modTree->expandAll();
        modTree->setCurrentItem(sel);
        // (the printer's printer.cfg is never written: fitted parts it does not have are said, with where their lines come from)
        modNote->setText(QStringList{runningNow ? tr("The printer is running: mods installed or removed now take effect on the simulated printer at the next start.") : QString(),
                                     r["note"].toString()}.filter(QRegularExpression(QStringLiteral("."))).join("\n"));
        showMod();
    }

    QJsonObject currentMod() const
    {
        QString id = modTree->currentItem() ? modTree->currentItem()->data(0, Qt::UserRole).toString() : QString();
        for (const auto &v : modsData["mods"].toArray())
            if (v.toObject()["id"].toString() == id && !id.isEmpty())
                return v.toObject();
        return {};
    }

    void showMod()
    {
        const QJsonObject m = currentMod();
        modFit->setEnabled(m["available"].toBool());
        modFit->setText(m["installed"].toBool() ? tr("Change…") : tr("Install…"));
        modRemove->setEnabled(m["installed"].toBool());
        if (m.isEmpty())
            return modText->clear();
        QString t = tr("<h3>%1</h3><p>%2</p>").arg(m["name"].toString().toHtmlEscaped(), m["summary"].toString().toHtmlEscaped());
        if (!m["simulated"].toString().isEmpty())
            t += tr("<p><b>On the simulated printer:</b> %1</p>").arg(m["simulated"].toString().toHtmlEscaped());
        if (!m["available"].toBool())
            t += tr("<p><b>Not available yet:</b> %1</p>").arg(m["why_not"].toString().toHtmlEscaped());
        if (m["installed"].toBool()) {
            QStringList v;
            const QJsonObject vals = m["values"].toObject();
            for (const QString &k : vals.keys())
                v << QStringLiteral("%1: %2").arg(k, vals[k].toVariant().toString());
            t += tr("<p><b>Installed</b> (%1)</p>").arg(v.join(", ").toHtmlEscaped());
        }
        modText->setText(t);
    }

    void setMod(bool install)
    {
        const QJsonObject m = currentMod();
        if (m.isEmpty())
            return;
        QJsonObject values;
        if (install && !askModValues(this, m, modsData, &values))
            return;
        QByteArray i = current.toUtf8(), mod = m["id"].toString().toUtf8(), v = QJsonDocument(values).toJson(QJsonDocument::Compact);
        async(this, [i, mod, install, v] { return take(nvm_set_mod_json(i.constData(), mod.constData(), install, v.constData())); }, [this](const QJsonObject &r) {
            complain(this, r);
            loaded.remove("hardware");
            refreshStatus();
            loadMods();
            loadTab();
        });
    }

    // ---- Files

    void buildFiles()
    {
        auto *page = new QWidget;
        auto *l = new QVBoxLayout(page);
        filesLead = new QLabel;
        filesLead->setWordWrap(true);
        l->addWidget(filesLead);
        files = new QTreeWidget;
        files->setHeaderLabels({tr("G-code file"), tr("Size")});
        files->setRootIsDecorated(false);
        files->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        l->addWidget(files, 1);
        addFile = new QPushButton(tr("Add a G-code file…"));
        l->addWidget(addFile, 0, Qt::AlignLeft);
        connect(addFile, &QPushButton::clicked, this, [this] {
            QString f = QFileDialog::getOpenFileName(this, tr("Put a G-code file on the printer"), QString(), tr("G-code (*.gcode *.g);;All files (*)"));
            if (f.isEmpty())
                return;
            QByteArray i = current.toUtf8(), p = f.toUtf8();
            addFile->setEnabled(false);
            async(this, [i, p] { return take(nvm_upload_json(i.constData(), p.constData())); }, [this](const QJsonObject &r) {
                complain(this, r);
                loaded.remove("files");
                loadTab();
            });
        });
        // While it runs with adb: this computer's files beside the printer's, as in its own
        // window (files.h), made when the tab comes to the front. Off, or without adb: the list
        // above, and a file put on its storage for its next start.
        filesStack = new QStackedWidget;
        filesStack->addWidget(shell::framed(page));
        filesList = page;
        tabs->addTab(filesStack, tr("Files"));
    }

    // ---- Logs

    // A line of a log that says something went wrong
    static bool logProblem(const QString &line)
    {
        static const QRegularExpression bad(QStringLiteral("error|fail|shutdown|panic|cannot|could not|not found|refus|timed? ?out|unable|lost communication|traceback|exception|^!!"),
                                            QRegularExpression::CaseInsensitiveOption);
        // (Klipper lists the methods it offers, "shutdown_machine" among them: not trouble; nor are the
        // questions Creality's Klipper writes down whole, with every object's name in them)
        return bad.match(line).hasMatch() && !line.contains(QLatin1String("registering remote method")) && !line.contains(QLatin1String("webhooks:_handle_query"));
    }

    // a line of the log view that is scribbler's annotation, not the log's (its block's user state)
    enum { ANNOTATION = 7001 };

    // In a log: the lines that say something went wrong stand out, the rest is dimmed
    class LogMarks : public QSyntaxHighlighter
    {
    public:
        using QSyntaxHighlighter::QSyntaxHighlighter;

    protected:
        void highlightBlock(const QString &text) override
        {
            const shell::Look l = shell::look();
            QTextCharFormat f;
            if (currentBlock().userState() == ANNOTATION) {     // (scribbler's line under one of Klipper's: not in the log itself)
                f.setForeground(l.badText);
                f.setBackground(l.badBack);
                f.setFontItalic(true);
            } else if (logProblem(text)) {
                f.setForeground(l.waitText);
                f.setFontWeight(QFont::DemiBold);
            } else {
                f.setForeground(l.soft);
            }
            setFormat(0, int(text.size()), f);
        }
    };

    void buildLogs()
    {
        const shell::Look look = shell::look();
        auto *page = new QWidget;
        page->setStyleSheet(shell::sheet(look));
        auto *l = new QVBoxLayout(page);
        // what went wrong, as far as the logs say: the start's last trouble and Klipper's last error
        logWrong = new QFrame;
        logWrong->setObjectName(QStringLiteral("shellNote"));
        auto *wl = new QVBoxLayout(logWrong);
        wl->setContentsMargins(14, 8, 14, 8);
        wl->setSpacing(2);
        for (int k = 0; k < 2; k++) {
            auto *row = new QHBoxLayout;
            row->setSpacing(10);
            logWrongLine[k] = new shell::OneLine;
            logWrongLine[k]->setColor(look.noteText);
            row->addWidget(logWrongLine[k], 1);
            logWrongShow[k] = new QPushButton(tr("Show"));
            logWrongShow[k]->setProperty("shell", "notelink");
            logWrongShow[k]->setStyleSheet(QStringLiteral("QPushButton { padding: 2px 0; }"));
            logWrongShow[k]->setCursor(Qt::PointingHandCursor);
            connect(logWrongShow[k], &QPushButton::clicked, this, [this, k] {
                logJump = logWrongText[k];
                const int at = logWhich->findData(k ? "klippy" : "launch");
                if (logWhich->currentIndex() == at)
                    jumpInLog();
                else
                    logWhich->setCurrentIndex(at);
            });
            row->addWidget(logWrongShow[k]);
            wl->addLayout(row);
        }
        // ... and why, where a chip crashed (the run's record): in red, with its crash report
        {
            auto *row = new QHBoxLayout;
            row->setSpacing(10);
            logCrashLine = new shell::OneLine;
            logCrashLine->setColor(look.badText);
            row->addWidget(logCrashLine, 1);
            logCrashShow = new QPushButton(tr("Crash report"));
            logCrashShow->setProperty("shell", "notelink");
            logCrashShow->setStyleSheet(QStringLiteral("QPushButton { padding: 2px 0; }"));
            logCrashShow->setCursor(Qt::PointingHandCursor);
            connect(logCrashShow, &QPushButton::clicked, this, [this] { openInFolderOf(status.value(QLatin1String("chip_crash")).toObject()["report"].toString()); });
            row->addWidget(logCrashShow);
            logCrashRow = new QWidget;
            row->setContentsMargins(0, 0, 0, 0);
            logCrashRow->setLayout(row);
            logCrashRow->hide();
            wl->addWidget(logCrashRow);
        }
        logWrong->hide();
        l->addWidget(logWrong);
        logFine = new QLabel;
        logFine->setEnabled(false);
        logFine->hide();
        l->addWidget(logFine);
        auto *row = new QHBoxLayout;
        logWhich = new QComboBox;
        logWhich->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        logWhich->setAccessibleName(tr("Which log"));
        row->addWidget(logWhich);
        logFind = new QLineEdit;
        logFind->setPlaceholderText(tr("Find in this log"));
        logFind->setAccessibleName(tr("Find in this log"));
        logFind->setClearButtonEnabled(true);
        logFind->setMaximumWidth(260);
        logFind->setToolTip(tr("Enter: next match; Shift+Enter: previous match"));
        logFind->installEventFilter(this);
        row->addWidget(logFind, 1);
        logFound = new QLabel;
        logFound->setEnabled(false);
        row->addWidget(logFound);
        logFollow = new QCheckBox(tr("Follow"));
        logFollow->setChecked(true);
        row->addWidget(logFollow);
        auto *again = new QPushButton(tr("Reload"));
        row->addWidget(again);
        logHint = new shell::OneLine;
        logHint->setColor(look.softer);
        row->addWidget(logHint, 2);
        l->addLayout(row);
        logText = new QPlainTextEdit;
        logText->setReadOnly(true);
        logText->setLineWrapMode(QPlainTextEdit::NoWrap);
        logText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        logMarks = new LogMarks(logText->document());
        l->addWidget(logText, 1);
        connect(logWhich, &QComboBox::currentIndexChanged, this, [this] { readLog(); });
        connect(again, &QPushButton::clicked, this, [this] { readLog(); });
        connect(logFind, &QLineEdit::textChanged, this, [this] {
            findInLog(0);
            // (looking for something: in all of the log the library gives, not only the last lines shown otherwise)
            if (logFind->text().isEmpty() == logDeep)
                readLog();
        });
        connect(logFind, &QLineEdit::returnPressed, this, [this] { findInLog(1); });
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this] {
            if (shell::inner(tabs->currentWidget()) == logText->parentWidget() && logFollow->isChecked() && runningNow && isVisible() && logFind->text().isEmpty())
                readLog();
        });
        t->start(2500);
        tabs->addTab(shell::framed(page), tr("Logs"));
    }

    // The text of the field in the log: every place marked, one of them the place the view is at.
    // step: 0 the first from where the view is, 1 the next, -1 the one before
    void findInLog(int step)
    {
        const QString want = logFind->text();
        QList<QTextEdit::ExtraSelection> marks;
        logFound->clear();
        if (want.isEmpty()) {
            logText->setExtraSelections(marks);
            return;
        }
        const shell::Look l = shell::look();
        QTextDocument *doc = logText->document();
        QList<QTextCursor> found;
        for (QTextCursor c = doc->find(want, 0); !c.isNull() && found.size() < 2000; c = doc->find(want, c))
            if (c.block().userState() != ANNOTATION)        // (scribbler's own lines are not the log's)
                found << c;
        if (found.isEmpty()) {
            logText->setExtraSelections(marks);
            logFound->setText(logDeep ? tr("not found in the %1 lines of this log").arg(QLocale().toString(doc->blockCount())) : tr("not found in this log"));
            return;
        }
        // (the place: the one at or after the cursor, or the next / the one before it)
        const int here = logText->textCursor().selectionStart();
        int at = 0;
        while (at < found.size() - 1 && found[at].selectionStart() < here)
            at++;
        if (step && found[at].selectionStart() == here)
            at = int((at + step + found.size()) % found.size());
        else if (step < 0)
            at = int((at - 1 + found.size()) % found.size());
        for (int k = 0; k < found.size(); k++) {
            QTextEdit::ExtraSelection m;
            m.cursor = found[k];
            m.format.setBackground(k == at ? l.accent : l.picked);
            m.format.setForeground(k == at ? QColor(Qt::white) : l.text);
            marks << m;
        }
        logText->setExtraSelections(marks);
        QTextCursor c = found[at];
        c.setPosition(c.selectionStart());
        logText->setTextCursor(c);
        logText->centerCursor();
        logFound->setText(logDeep ? tr("%1 of %2 in %3 lines").arg(at + 1).arg(found.size()).arg(QLocale().toString(doc->blockCount())) : tr("%1 of %2").arg(at + 1).arg(found.size()));
    }

    // to the line the note at the top spoke of
    void jumpInLog()
    {
        if (logJump.isEmpty())
            return;
        const QTextCursor c = logText->document()->find(logJump.left(120), logText->document()->characterCount() - 1, QTextDocument::FindBackward);
        if (!c.isNull()) {
            logFollow->setChecked(false);
            QTextCursor at = c;
            at.setPosition(c.selectionStart());
            logText->setTextCursor(at);
            logText->centerCursor();
            QTextEdit::ExtraSelection m;
            m.cursor = c;
            m.cursor.select(QTextCursor::LineUnderCursor);
            m.format.setBackground(shell::look().noteBack);
            logText->setExtraSelections({m});
            logJump.clear();
        }
    }

    // The note over the logs: the last line of the start's log and of Klipper's that says something
    // went wrong (each with "Show"), or a quiet line that there is none
    void readWrong()
    {
        QByteArray i = current.toUtf8();
        QString asked = current;
        async(this, [i] { return QJsonObject{{"launch", take(nvm_log_json(i.constData(), "launch", 400))["text"]}, {"klippy", take(nvm_log_json(i.constData(), "klippy", 400))["text"]}}; },
              [this, asked](const QJsonObject &r) {
            if (asked != current)
                return;
            bool any = false;
            for (int k = 0; k < 2; k++) {
                const QStringList lines = r[k ? "klippy" : "launch"].toString().split('\n');
                QString last;
                for (qsizetype n = lines.size() - 1; n >= 0 && last.isEmpty(); n--) {
                    // (Klipper's log repeats its configuration: a setting's name is not an error)
                    const bool setting = k && QRegularExpression(QStringLiteral("^[a-z_0-9]+ ?[=:]")).match(lines[n]).hasMatch();
                    if (!setting && logProblem(lines[n]))
                        last = lines[n].trimmed();
                }
                logWrongText[k] = last;
                logWrongLine[k]->setText(last.isEmpty() ? QString() : (k ? tr("Klipper's last error: %1") : tr("Last start: %1")).arg(last));
                logWrongLine[k]->setVisible(!last.isEmpty());
                logWrongShow[k]->setVisible(!last.isEmpty());
                any = any || !last.isEmpty();
            }
            // a chip crashed in this run: said under Klipper's error, as its cause
            const QJsonObject crash = status["running"].toBool() ? status.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
            if (!crash.isEmpty() && crash["over"].isNull()) {
                const QString chip = crash["klipper_name"].toString(crash["chip"].toString()), words = crash["words"].toString();
                const bool loop = crash["kind"].toString() == "loop", after = !logWrongText[1].isEmpty();
                logCrashLine->setText(loop ? (after ? tr("… because chip \"%1\" keeps resetting: %2") : tr("Chip \"%1\" keeps resetting: %2")).arg(chip, words)
                                           : (after ? tr("… because chip \"%1\" crashed at %2: it locked up, %3") : tr("Chip \"%1\" crashed at %2: it locked up, %3")).arg(chip, shell::crashTime(crash), words));
                logCrashShow->setVisible(!crash["report"].toString().isEmpty());
                logCrashRow->show();
                any = true;
            } else {
                logCrashRow->hide();
            }
            logWrong->setVisible(any);
            logFine->setText(tr("No errors in the start log or Klipper's log."));
            logFine->setVisible(!any);
        });
    }

    void readLog()
    {
        QString which = logWhich->currentData().toString();
        if (which.isEmpty() || current.isEmpty() || logBusy)
            return;
        logBusy = true;
        logHint->setText(which == "klippy" ? tr("Read from the printer's storage: while it is running, the last lines may be missing.") : QString());
        QByteArray i = current.toUtf8(), w = which.toUtf8();
        // (the last 400 lines to read along; while something is looked for, as much as the library gives: LOG_ALL lines)
        const bool deep = !logFind->text().isEmpty();
        QString asked = current + "/" + which;
        async(this, [i, w, deep] { return take(nvm_log_json(i.constData(), w.constData(), deep ? LOG_ALL : 400)); }, [this, asked, deep](const QJsonObject &r) {
            logBusy = false;
            if (asked != current + "/" + logWhich->currentData().toString() || deep != !logFind->text().isEmpty())
                return readLog();
            logDeep = deep;
            const QString t = r["text"].toString();
            // Klipper's log while a chip of this run crashed: scribbler's lines under Klipper's words for it (the core
            // says which: nvm_crash_json "annotate"), drawn here only - the log itself is not changed
            const QJsonObject crash = status["running"].toBool() ? status.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
            const bool annotate = logWhich->currentData().toString() == "klippy" && !crash.isEmpty() && crash["over"].isNull();
            const QString key = annotate ? crash["chip"].toString() + QString::number(crash["since"].toDouble()) : QString();
            if (t == logRaw && key == logAnnotated)
                return jumpInLog();
            if (!annotate)
                return showLog(t, QJsonArray(), key);
            QJsonArray lines;
            for (const QString &line : t.split('\n'))
                lines.append(line);
            const QByteArray i = current.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "annotate"}, {"lines", lines}}).toJson(QJsonDocument::Compact);
            logBusy = true;
            async(this, [i, j] { return take(nvm_crash_json(i.constData(), j.constData())); }, [this, t, key, asked](const QJsonObject &a) {
                logBusy = false;
                if (asked != current + "/" + logWhich->currentData().toString())
                    return readLog();
                showLog(t, a["ok"].toBool() ? a["notes"].toArray() : QJsonArray(), key);
            });
        });
    }

    // the log's text in the view, with scribbler's line under each one the core annotated (notes: one per line)
    void showLog(const QString &t, const QJsonArray &notes, const QString &key)
    {
        logRaw = t;
        logAnnotated = key;
        QString shown = t;
        QList<int> marks;       // (the blocks that are annotations)
        if (!notes.isEmpty()) {
            const QStringList lines = t.split('\n');
            QStringList out;
            for (qsizetype n = 0; n < lines.size(); n++) {
                out << lines[n];
                const QJsonObject note = n < notes.size() ? notes[n].toObject() : QJsonObject();
                if (note.isEmpty())
                    continue;
                marks << int(out.size());
                out << QStringLiteral("    \u258d scribbler: %1").arg(shell::crashLocal(note, note["first"].toBool(true) ? note["text"].toString() : note["again"].toString(note["text"].toString())));
            }
            shown = out.join('\n');
        }
        QScrollBar *sb = logText->verticalScrollBar();
        bool atEnd = sb->value() >= sb->maximum() - 4;
        int at = sb->value();
        logText->setPlainText(shown);
        for (int b : std::as_const(marks))
            logText->document()->findBlockByNumber(b).setUserState(ANNOTATION);
        if (!marks.isEmpty())
            logMarks->rehighlight();
        sb->setValue(atEnd || logFollow->isChecked() ? sb->maximum() : at);
        if (!logFind->text().isEmpty())
            findInLog(0);
        jumpInLog();
    }

    // ---- Settings

    // The page of everything that is set for the printer (settings.h)
    void buildSettings()
    {
        settingsPage = new SettingsPage;
        settingsPage->onChanged = [this] {
            refreshList();
            refreshStatus();
        };
        // (each chip's run mode: on the Hardware page)
        settingsPage->onChips = [this] { showTab(tr("Hardware")); };
        settingsPage->onHardware = [this](const QString &what, const QString &arg) {
            showTab(tr("Hardware"));
            QTimer::singleShot(700, hwPage, [this, what, arg] { hwPage->play(what, arg); });
        };
        tabs->addTab(settingsPage, tr("Settings"));
    }

    // what the tab in front shows is read when it comes to the front, once for a printer and state
    void loadTab()
    {
        if (current.isEmpty())
            return;
        QByteArray i = current.toUtf8();
        QString asked = current;
        QWidget *w = shell::inner(tabs->currentWidget());
        auto fresh = [this, asked](const QString &what) {
            if (loaded.contains(what))
                return false;
            loaded.insert(what);
            return true;
        };
        if (w == screenPage && !inTab) {        // (only while its tab is in front)
            inTab = new PrinterWindow(current, [this] { refreshList(); }, true);
            inTab->openSettings = [this] { showTab(tr("Settings")); };
            inTab->openHardware = [this] { showTab(tr("Hardware")); };
            previewHolder->addWidget(inTab);
        } else if (w != screenPage && inTab) {
            delete inTab;
            inTab = nullptr;
        }
        if (w == hwPage)
            hwPage->load(current);
        const bool panes = w == filesStack && runningNow && status["settings"].toObject()["adb"].toBool();
        if (panes && !filesPanes) {
            filesPanes = new FilesPage(current);
            filesStack->addWidget(filesPanes);
            filesStack->setCurrentWidget(filesPanes);
        } else if (!panes && filesPanes && (w != filesStack || !runningNow)) {
            delete filesPanes;
            filesPanes = nullptr;
            loaded.remove("files");
        }
        if (w == filesStack && status.isEmpty() && runningNow)        // (whether it has adb is not known yet)
            QTimer::singleShot(400, this, [this] { loadTab(); });
        if (w == filesStack && !filesPanes && fresh("files")) {
            filesLead->setText(runningNow ? tr("The printer is running: you can only add files to its storage here while it is off. To plug in a USB stick while it runs, use the USB page of the printer's window.") : tr("Files added here are on the printer's own storage when it starts, as if copied from a USB stick."));
            addFile->setEnabled(!runningNow);
            async(this, [i] { return take(nvm_files_json(i.constData())); }, [this, asked](const QJsonObject &r) {
                if (asked != current)
                    return;
                files->clear();
                for (const auto &v : r["files"].toArray())
                    new QTreeWidgetItem(files, {v.toObject()["name"].toString(), human(v.toObject()["bytes"].toDouble())});
                if (!files->topLevelItemCount())
                    new QTreeWidgetItem(files, {tr("No files")});
            });
        } else if (w == logText->parentWidget() && fresh("logs")) {
            async(this, [i] { return take(nvm_logs_json(i.constData())); }, [this, asked](const QJsonObject &r) {
                if (asked != current)
                    return;
                QString keep = logWhich->currentData().toString();
                QSignalBlocker b(logWhich);
                logWhich->clear();
                for (const auto &v : r["logs"].toArray())
                    logWhich->addItem(v.toObject()["name"].toString(), v.toObject()["id"].toString());
                logWhich->setCurrentIndex(qMax(0, logWhich->findData(keep)));
                b.unblock();
                logText->clear();
                logRaw.clear();
                readLog();
                readWrong();
            });
        } else if (w == settingsPage) {
            settingsPage->setPrinter(current);
            settingsPage->refresh();
        }
    }

    // ---- actions

    void newPrinter()
    {
        NewPrinterDialog d(this);
        if (d.exec() == QDialog::Accepted) {
            wanted = d.made;
            refreshList();
            // a Klipper printer of the user's own: next, its hardware as read from its printer.cfg (the Hardware page)
            if (d.madeOwn)
                showTab(tr("Hardware"));
        }
    }

    void renamePrinter()
    {
        if (current.isEmpty())
            return;
        bool ok = false;
        const QString to = QInputDialog::getText(this, tr("Rename the printer"), tr("Name shown in the list and on its window"), QLineEdit::Normal, currentName, &ok).trimmed();
        if (!ok || to.isEmpty() || to == currentName)
            return;
        QByteArray i = current.toUtf8(), v = QJsonDocument(QJsonObject{{"name", to}}).toJson(QJsonDocument::Compact);
        async(this, [i, v] { return take(nvm_set_settings_json(i.constData(), v.constData())); }, [this](const QJsonObject &r) {
            complain(this, r);
            refreshList();
            refreshStatus();
        });
    }

    // a printer made by the core from a snapshot or as a copy: said in the status bar while it is made, marked when it is there
    void makeBySnapshot(const QString &what, const QString &of, const QString &name, const QString &saying)
    {
        statusBar()->showMessage(saying);
        const QByteArray w = what.toUtf8(), o = of.toUtf8(), n = name.toUtf8();
        async(this, [w, o, n] { return take(nvm_snapshot_do_json(w.constData(), o.constData(), n.constData(), "", nullptr, nullptr)); }, [this](const QJsonObject &r) {
            statusBar()->clearMessage();
            complain(this, r);
            if (r["ok"].toBool())
                wanted = r["id"].toString();
            refreshList();
        });
    }

    void duplicatePrinter()
    {
        if (current.isEmpty() || runningNow)
            return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Duplicate the printer"), tr("Another printer like \"%1\", with a copy of its current storage. Name:").arg(currentName),
                                                   QLineEdit::Normal, tr("%1 copy").arg(currentName), &ok).trimmed();
        if (ok && !name.isEmpty())
            makeBySnapshot("copy", current, name, tr("Copying \"%1\"…").arg(currentName));
    }

    void takeSnapshot()
    {
        if (current.isEmpty() || runningNow)
            return;
        QDialog d(this);
        d.setWindowTitle(tr("Take a snapshot"));
        auto *form = new QFormLayout(&d);
        auto *lead = new QLabel(tr("Saves the state of \"%1\" under a name. You can create printers from it later, in seconds.").arg(currentName));
        lead->setWordWrap(true);
        form->addRow(lead);
        auto *name = new QLineEdit(QString(current).left(60));
        name->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[a-z0-9][a-z0-9._-]{0,79}")), name));
        name->setToolTip(tr("Lower-case letters, digits, - _ and ."));
        form->addRow(tr("Name"), name);
        auto *note = new QLineEdit;
        note->setPlaceholderText(tr("Its state: self-check done, SimpleAF installed …"));
        form->addRow(tr("Description"), note);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        bb->addButton(tr("Take the snapshot"), QDialogButtonBox::AcceptRole);
        connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        form->addRow(bb);
        d.setMinimumWidth(460);
        if (d.exec() != QDialog::Accepted || name->text().isEmpty())
            return;
        statusBar()->showMessage(tr("Taking the snapshot \"%1\"…").arg(name->text()));
        const QByteArray o = current.toUtf8(), n = name->text().toUtf8(), t = note->text().toUtf8();
        const QString said = name->text();
        async(this, [o, n, t] { return take(nvm_snapshot_do_json("take", o.constData(), n.constData(), t.constData(), nullptr, nullptr)); }, [this, said](const QJsonObject &r) {
            statusBar()->clearMessage();
            complain(this, r);
            if (r["ok"].toBool())
                statusBar()->showMessage(tr("Snapshot \"%1\" taken. Use File > New from a snapshot to create printers from it.").arg(said), 8000);
        });
    }

    // A printer from a snapshot: the snapshots there are, one chosen, a name
    void newFromSnapshot(const QString &grab = QString())
    {
        QDialog d(this);
        d.setWindowTitle(tr("New printer from a snapshot"));
        auto *l = new QVBoxLayout(&d);
        auto *lead = new QLabel(tr("A snapshot is a printer's saved state. A printer created from one is ready in seconds, in that state, with its own name and ports."));
        lead->setWordWrap(true);
        l->addWidget(lead);
        auto *tree = new QTreeWidget;
        tree->setHeaderLabels({tr("Snapshot"), tr("Model"), tr("Taken"), tr("Description")});
        tree->setRootIsDecorated(false);
        tree->setAlternatingRowColors(true);
        tree->setTextElideMode(Qt::ElideRight);
        for (const auto &v : take(nvm_snapshots_json())["snapshots"].toArray()) {
            const QJsonObject s = v.toObject();
            auto *it = new QTreeWidgetItem(tree, {s["name"].toString(), s["model_name"].toString(), s["date"].toString().left(10), s["note"].toString()});
            it->setToolTip(3, QStringLiteral("<p>%1</p>").arg(s["note"].toString().toHtmlEscaped()));
            it->setData(0, Qt::UserRole, s["printer_name"].toString());
        }
        for (int c = 0; c < 3; c++)
            tree->resizeColumnToContents(c);
        l->addWidget(tree, 1);
        auto *about = new QLabel;
        about->setWordWrap(true);
        about->setEnabled(false);
        about->setMinimumHeight(about->fontMetrics().lineSpacing() * 3);
        about->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        l->addWidget(about);
        auto *form = new QFormLayout;
        auto *name = new QLineEdit;
        name->setMaxLength(60);
        form->addRow(tr("Name of the new printer"), name);
        l->addLayout(form);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Cancel);
        QPushButton *make = bb->addButton(tr("Create the printer"), QDialogButtonBox::AcceptRole);
        make->setEnabled(false);
        connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        l->addWidget(bb);
        auto follow = [tree, make, name] { make->setEnabled(tree->currentItem() && !name->text().trimmed().isEmpty()); };
        connect(name, &QLineEdit::textChanged, &d, follow);
        connect(tree, &QTreeWidget::currentItemChanged, &d, [tree, name, about, follow] {
            if (QTreeWidgetItem *it = tree->currentItem()) {
                about->setText(it->text(3));
                if (!name->isModified())
                    name->setText(tr("%1 from %2").arg(it->text(1), it->text(0)));
            }
            follow();
        });
        connect(tree, &QTreeWidget::itemDoubleClicked, &d, [make] { if (make->isEnabled()) make->click(); });
        if (!tree->topLevelItemCount())
            about->setText(tr("No snapshots yet. To take one, switch a printer off and choose Printer > Take a snapshot."));
        else
            tree->setCurrentItem(tree->topLevelItem(0));
        d.resize(820, 520);
        if (!grab.isEmpty())        // (for a picture of it: taken after a moment, then closed)
            QTimer::singleShot(900, &d, [&d, grab] {
                d.grab().save(grab);
                d.reject();
            });
        if (d.exec() != QDialog::Accepted || !tree->currentItem())
            return;
        makeBySnapshot("from", tree->currentItem()->text(0), name->text().trimmed(), tr("Creating \"%1\" from the snapshot %2…").arg(name->text().trimmed(), tree->currentItem()->text(0)));
    }

    void start()
    {
        if (current.isEmpty() || starting)
            return;
        starting = true;
        startingId = current;
        startAct->setEnabled(false);
        statusBar()->showMessage(tr("Starting \"%1\"…").arg(currentName));
        refreshList();      // (its row says "starting…")
        QByteArray i = current.toUtf8();
        QString id = current;
        async(this, [i] { return take(nvm_start_json(i.constData())); }, [this, id](const QJsonObject &r) {
            starting = false;
            statusBar()->clearMessage();
            // (a network whose part is disabled: said with the ways out, hwsettings.h)
            if (r["ok"].toBool() || !hwk::startRefused(this, currentName, r["error"].toString(), [this] { showTab(tr("Settings")); }, [this, id](const QString &part) {
                    const QByteArray i = id.toUtf8(), o = QJsonDocument(QJsonObject{{"op", "enable"}, {"what", part}}).toJson(QJsonDocument::Compact);
                    async(this, [i, o] { return take(nvm_hw_do_json(i.constData(), o.constData())); }, [this](const QJsonObject &e) {
                        complain(this, e);
                        if (e["ok"].toBool())
                            start();
                    });
                }))
                complain(this, r);
            refreshList();
            if (!r["ok"].toBool())
                return;
            PrinterWindow *w = openWindow(id);
            if (!r["note"].toString().isEmpty())
                QMessageBox::information(w, tr("scribbler"), r["note"].toString());
        });
    }

    // Restart (the Hardware page's "Restart now"): asked only where a print would be lost, as Power off
    void restartCurrent()
    {
        if (current.isEmpty() || !runningNow)
            return;
        const QString id = current, name = currentName;
        auto go = [this, id] {
            QByteArray i = id.toUtf8();
            statusBar()->showMessage(tr("Restarting…"));
            hwPage->restarting();
            async(this, [i] { take(nvm_stop_json(i.constData())); return take(nvm_start_json(i.constData())); }, [this](const QJsonObject &r) {
                statusBar()->clearMessage();
                complain(this, r);
                refreshList();
                hwPage->restarted(r["ok"].toBool());
                hwPage->load(current);
            });
        };
        if (status["services"].toObject()["job"].toString().isEmpty()) {
            if (sureToCut(this, windowTitle(), name, QString(), true))
                go();
            return;
        }
        QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_lan_json(i.constData(), "status", "")); }, [this, name, go](const QJsonObject &r) {
            if (sureToCut(this, windowTitle(), name, r["ok"].toBool() ? r["job"].toObject()["state"].toString() : QString(), true))
                go();
        });
    }

    // Power off: asked only where a print would be lost (what the printer's network says of its job),
    // or where that cannot be told
    void powerOff()
    {
        if (current.isEmpty() || !runningNow)
            return;
        const QString id = current, name = currentName;
        auto go = [this, id] {
            QByteArray i = id.toUtf8();
            async(this, [i] { return take(nvm_stop_json(i.constData())); }, [this](const QJsonObject &r) { complain(this, r); refreshList(); });
        };
        if (status["services"].toObject()["job"].toString().isEmpty()) {     // nothing to ask the job of
            if (sureToCut(this, windowTitle(), name, QString(), false))
                go();
            return;
        }
        QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_lan_json(i.constData(), "status", "")); }, [this, name, go](const QJsonObject &r) {
            if (sureToCut(this, windowTitle(), name, r["ok"].toBool() ? r["job"].toObject()["state"].toString() : QString(), false))
                go();
        });
    }

    void removePrinter()
    {
        if (current.isEmpty() || runningNow)
            return;
        // (a disk image outside the printer's folder is not deleted with it: status's disk, diskimage.rs)
        const QJsonObject disk = status["disk"].toObject();
        const QString kept = disk["in_folder"].toBool(true) ? QString()
                             : QStringLiteral(" ") + tr("Its disk image, %1, is outside the printer's folder and is kept.").arg(QDir::toNativeSeparators(disk["path"].toString()));
        if (!sure(this, windowTitle(), tr("Remove \"%1\"?").arg(currentName),
                  tr("The printer is deleted along with its storage and everything on it. This cannot be undone.") + kept, tr("Remove the printer")))
            return;
        if (PrinterWindow *w = windows.take(current)) {
            w->quiet = true;
            w->close();
            w->deleteLater();
        }
        QByteArray i = current.toUtf8();
        async(this, [i] { return take(nvm_delete_json(i.constData())); }, [this](const QJsonObject &r) { complain(this, r); refreshList(); });
    }

    QAction *newAct, *startAct, *showAct, *offAct, *removeAct;
    QAction *fromAct, *renameAct, *copyAct, *snapAct, *reportAct;
    wizard::Page *wiz = nullptr;
    bool wizardUp = false;      // the wizard in front, though a printer is marked

    // a printer marked in the list as by hand (the row not there yet: marked all the same)
    void markPrinter(const QString &id)
    {
        for (int i = 0; i < list->count(); i++)
            if (list->item(i)->data(Qt::UserRole).toString() == id)
                list->setCurrentRow(i);
        if (current != id)
            select(id);
        else
            stack->setCurrentIndex(id.isEmpty() || wizardUp ? 0 : 1);      // (chosen already, behind the wizard)
    }
    // the crashes notified on the desktop: printer, chip and the time it was seen (once each); only those seen after
    // this launcher started (a crash from before is said by the list's red row)
    QSet<QString> notified, flashNotified;
    const double launcherStart = double(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
    bool othersBusy = false;
    int othersAt = 0;
    QListWidget *list;
    QStackedWidget *stack;
    QTabWidget *tabs;
    QHash<QString, PrinterWindow *> windows;
    QString work, current, currentName, wanted, startingId;
    QLineEdit *filter;
    shell::PrinterSide *side;
    shell::PrinterHeader *header;
    OverviewPage *overview;
    QWidget *screenPage, *modsPage, *filesList = nullptr;
    QStackedWidget *filesStack = nullptr;
    FilesPage *filesPanes = nullptr;        // the Files tab while the printer runs with adb
    QDialog *modsDialog = nullptr;
    QJsonObject status, modsData, job;
    bool jobBusy = false;
    QSet<QString> loaded;
    int runningCount = 0;
    bool runningNow = false, starting = false, listBusy = false, statusBusy = false, logBusy = false;
    bool quitSettled = false;       // what becomes of the running printers is settled (settleQuit)

    QVBoxLayout *previewHolder;
    PrinterWindow *inTab = nullptr;     // the Screen tab's content: the printer's window's views, embedded
    HardwarePage *hwPage;
    QTreeWidget *modTree, *files;
    QLabel *modText, *modNote, *filesLead;
    shell::OneLine *logHint;
    QFrame *logWrong = nullptr;             // the note over the logs: what went wrong
    QWidget *logCrashRow = nullptr;         // ... and a chip that crashed, as its cause
    shell::OneLine *logCrashLine = nullptr;
    QPushButton *logCrashShow = nullptr;
    QSyntaxHighlighter *logMarks = nullptr;
    QString logRaw, logAnnotated, crashSeen;           // the log's own text as shown, and the crash its annotations are of
    shell::OneLine *logWrongLine[2] = {};   // ... at its last start, and in Klipper
    QPushButton *logWrongShow[2] = {};
    QString logWrongText[2], logJump;       // the lines themselves; the one to go to once its log is read
    QLabel *logFine = nullptr, *logFound = nullptr;
    QLineEdit *logFind = nullptr;
    bool logDeep = false;                   // the log shown was read whole, for the find field
    enum { LOG_ALL = 60000 };
    QPushButton *modFit, *modRemove, *addFile;
    QComboBox *logWhich;
    QCheckBox *logFollow;
    QPlainTextEdit *logText;
    SettingsPage *settingsPage;
};

// ---------------------------------------------------------------------------------------------

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--camera"))     // a virtual webcam's pictures, headless (camera.h)
        return cameraMain(argc, argv);
    Machine3D::setDefaultFormat();
    QApplication app(argc, argv);
    QApplication::setApplicationName("scribbler");
    QApplication::setOrganizationName("scribbler");
    QApplication::setApplicationVersion(QStringLiteral(SCRIBBLER_VERSION));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/scribbler.png")));
    QApplication::setDesktopFileName(QStringLiteral("scribbler"));
    QApplication::setQuitOnLastWindowClosed(false);
    // light, dark or the system's (Preferences; --appearance and SCRIBBLER_APPEARANCE for one run: taken out of the arguments here)
    QStringList cli = app.arguments();
    appearance::Controller::get()->start(&cli);
    applyWebUiFirst();      // the launcher's preference, for the core's choice of a printer's web page
    // --timing FILE: only the timing measurement, as this program starts it, written to FILE (timing.h); beside any open launcher
    if (cli.value(1) == "--timing" && cli.size() >= 3) {
        TimingDialog d(nullptr, QFileInfo(cli[2]).absoluteFilePath());
        return d.exec();
    }
    // One launcher for a place of printers.  A second start (a shortcut clicked again, or
    // "--show ID" / "--start ID" / "--close ID" from a script) hands its request to the one that is open and
    // ends: each launcher opens windows of its own on the same printers, and with several the
    // desk fills with doubles.  The request is a line in a file beside the lock; the open
    // launcher watches the directory.  Not for the picture-taking modes (--selftest...).
    const QStringList args0 = cli;
    const QString work = take(nvm_about_json())["work"].toString();
    const QString requestFile = work + "/launcher-request";
    // The place may not be there yet (the first start of a package): the lock below is a file
    // in it, and a lock that cannot be made must not read as "another launcher is open".
    if (!work.isEmpty())
        QDir().mkpath(work);
    QLockFile only(work + "/launcher.lock");
    only.setStaleLockTime(0);
    // "--view ID": only that printer's window, beside whatever launcher is open - a second
    // look at a running printer, nothing more; it ends when the window is closed.
    const bool viewer = args0.value(1) == "--view" && args0.size() >= 3;
    // Which build this is, for a second launcher to tell the open one apart from itself: the
    // open one writes it beside the lock ("launcher.info": its process and this).
    const QString build = QStringLiteral(SCRIBBLER_VERSION " (built " __DATE__ " " __TIME__ ")");
    const QString infoFile = work + "/launcher.info";
    while (!work.isEmpty() && !viewer && !args0.value(1).startsWith("--selftest") && !only.tryLock(0)) {
        if (only.error() != QLockFile::LockFailedError) {
            // no other launcher: the lock file itself could not be made (the folder is missing
            // or cannot be written)
            const QString why = QObject::tr("Can't write to the printers folder: %1").arg(QDir::toNativeSeparators(work));
            fprintf(stderr, "scribbler: %s\n", qPrintable(why));
            if (args0.size() <= 1) {
                QMessageBox box(QMessageBox::Critical, QObject::tr("scribbler"), why);
                box.setInformativeText(QObject::tr("Create it or make it writable, then start the launcher again. You can choose another folder with the environment variable SCRIBBLER_WORK."));
                if (envSet("DIALOG_GRAB"))
                    QTimer::singleShot(1000, &box, [&box] {
                        box.grab().save(envValue("DIALOG_GRAB"));
                        box.reject();
                    });
                box.exec();
            }
            return 4;
        }
        qint64 pid = 0;
        QString host, program;
        only.getLockInfo(&pid, &host, &program);
        QFile info(infoFile);
        const QJsonObject open = info.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(info.readAll()).object() : QJsonObject();
        const bool known = open["pid"].toDouble() == double(pid);
        const bool same = known && open["build"].toString() == build;
        const QString other = known ? open["build"].toString() : QObject::tr("an older build that does not report its version");
        // the request: a line in a file the open launcher takes away when it has read it
        bool taken = false;
        QFile f(requestFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
            f.write((args0.mid(1, 2).join(' ') + "\n").toUtf8());
            f.close();
            QElapsedTimer waited;
            waited.start();
            while (!(taken = !QFile::exists(requestFile)) && waited.elapsed() < 4000)
                QThread::msleep(100);
        }
        const bool script = args0.size() > 1;       // --show / --start: from a script, which gets words and a status, no dialog
        if (taken && (same || script)) {
            if (!same)
                fprintf(stderr, "scribbler: handed to the launcher that is open (process %lld), which is another build: %s\n", (long long)pid, qPrintable(other));
            return 0;
        }
        if (!taken)
            QFile::remove(requestFile);
        if (script) {
            fprintf(stderr, "scribbler: a launcher is open for these printers (process %lld) and does not answer; nothing was done\n", (long long)pid);
            return 3;
        }
        QMessageBox box(QMessageBox::Information, QObject::tr("scribbler"), QString());
        QPushButton *again = nullptr;
        if (taken) {
            box.setText(QObject::tr("Another launcher is already open for these printers (process %1). It has been asked to show its window.").arg(pid));
            box.setInformativeText(QObject::tr("It is a different build from this one:\n  open: %1\n  this: %2\nTo use this one, close that launcher first - its printers can keep running - and start this one again.").arg(other, build));
            again = box.addButton(QObject::tr("Bring it to the front"), QMessageBox::ActionRole);
        } else {
            box.setIcon(QMessageBox::Warning);
            box.setText(QObject::tr("A launcher is already open for these printers (process %1), but it is not responding.").arg(pid));
            box.setInformativeText(QObject::tr("Its window may be hidden, or it is hung (%1). If it does not recover, end that process and start the launcher again. %2").arg(other,
                known ? QObject::tr("Printers it started keep running when it is ended that way (unless its Preferences are set to stop them on quit); the new launcher lists them.")
                      : QObject::tr("Printers started by such an old launcher keep running when it is ended; the new launcher lists them.")));
            again = box.addButton(QObject::tr("Try again"), QMessageBox::ActionRole);
        }
        box.addButton(QMessageBox::Close);
        if (envSet("DIALOG_GRAB"))      // (for a picture of it: taken after a second, then closed)
            QTimer::singleShot(1000, &box, [&box] {
                box.grab().save(envValue("DIALOG_GRAB"));
                box.reject();
            });
        box.exec();
        if (box.clickedButton() != again)
            return taken ? 0 : 3;
    }
    if (only.isLocked()) {
        QFile info(infoFile);
        if (info.open(QIODevice::WriteOnly | QIODevice::Truncate))
            info.write(QJsonDocument(QJsonObject{{"pid", double(QCoreApplication::applicationPid())}, {"build", build}}).toJson(QJsonDocument::Compact));
    }
    // However this program ends in an orderly way, the printers it started run on (only a crash or
    // a kill switches them off: see nvm_start_json); the place is free for the next launcher at
    // once; and should something hold the end up (a window waiting for a printer that hangs),
    // the process is gone a few seconds later all the same.
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&] {
        nvm_keep_running();
        if (only.isLocked()) {
            QFile::remove(infoFile);
            only.unlock();
        }
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(4));
            std::_Exit(0);
        }).detach();
    });

    Manager m;
    // Printers this launcher starts are tied to it only where its user chose to stop them when it
    // quits (a crash or kill then stops them too); a --view window ties nothing (quit.h)
    nvm_tie_starts(!viewer && quitting::remembered() == quitting::Choice::Stop ? 1 : 0);
#ifdef Q_OS_UNIX
    // SIGTERM (a service's restart, a kill), SIGINT, SIGHUP: an orderly end with nobody to ask
    quitting::EndSignals endSignals([&m](int s) { m.endUnattended(QString::fromLatin1(quitting::EndSignals::name(s))); }, &m);
#endif
#ifndef QT_NO_SESSIONMANAGER
    // the session ends (a logout, the computer shutting down): nothing asked either
    QObject::connect(&app, &QGuiApplication::commitDataRequest, &m, [&m](QSessionManager &) { m.settleQuit(QStringLiteral("the session ends")); });
#endif
    if (viewer) {
        m.quiet = true;
        QApplication::setQuitOnLastWindowClosed(true);
        m.openWindow(args0[2]);
    } else {
        m.show();
    }

    auto request = [&m](const QString &what, const QString &id) {
        if ((what == "--show" || what == "--start" || what == "--close") && !id.isEmpty()) {
            m.selectId(id);
            if (what == "--start")
                QTimer::singleShot(900, [&m] { m.startSelected(); });
            else if (what == "--close")
                QTimer::singleShot(900, [&m, id] { m.closeWindow(id); });
            else
                QTimer::singleShot(900, [&m, id] { m.openWindow(id); });
        } else {
            m.showNormal();
            m.raise();
            m.activateWindow();
        }
    };
    // Requests are taken by the launcher that has the lock, and by one only: the file is moved to
    // a name of this process's own before it is read (should two launchers ever watch one place -
    // a lock set aside by hand - each request is done once), and a launcher that finds another's
    // name in the lock leaves requests alone. The directory is watched, and looked at every second
    // besides: a watch can miss what happens on some file systems.
    QFileSystemWatcher asked;
    QTimer askedToo;
    if (only.isLocked()) {
        QFile::remove(requestFile);
        asked.addPath(work);
        auto takeRequests = [&] {
            if (!QFile::exists(requestFile))
                return;
            qint64 pid = 0;
            QString host, program;
            QLockFile now(work + "/launcher.lock");
            if (now.getLockInfo(&pid, &host, &program) && pid != QCoreApplication::applicationPid())
                return;     // (the place is another launcher's now)
            const QString mine = requestFile + "." + QString::number(QCoreApplication::applicationPid());
            QFile::remove(mine);
            if (!QFile::rename(requestFile, mine))
                return;
            QFile f(mine);
            if (!f.open(QIODevice::ReadOnly))
                return;
            const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
            f.close();
            QFile::remove(mine);
            for (const QString &l : lines)
                request(l.section(' ', 0, 0), l.section(' ', 1));
            if (lines.isEmpty())
                request(QString(), QString());
        };
        QObject::connect(&asked, &QFileSystemWatcher::directoryChanged, &m, takeRequests);
        QObject::connect(&askedToo, &QTimer::timeout, &m, takeRequests);
        askedToo.start(1000);
    }

    // For tests of the launcher itself: SCRIBBLER_MANAGER_PLAY="SECONDS WHAT ARG|...": select ID, start,
    // off (the marked printer's Power off), show ID, grab FILE.png, press BUTTON (of the question in front),
    // close (the launcher's window), grabmodal FILE.png (the question in front)
    for (const QString &step : envValue("MANAGER_PLAY").split('|', Qt::SkipEmptyParts))
        QTimer::singleShot(int(step.section(' ', 0, 0).toDouble() * 1000), &m, [&m, step] {
            const QString what = step.section(' ', 1, 1), arg = step.section(' ', 2);
            if (what == "select")
                m.selectId(arg);
            else if (what == "start")
                m.startSelected();
            else if (what == "off")
                m.powerOffSelected();
            else if (what == "show")
                m.openWindow(arg);
            else if (what == "grab")
                m.grab().save(arg);
            else if (what == "tab")
                m.showTab(arg);
            else if (what == "fromsnapshot")    // "fromsnapshot FILE.png": the dialog for a printer from a snapshot, its picture, closed again
                m.playFromSnapshot(arg);
            else if (what == "sort")            // "sort name|used"
                m.playSort(arg);
            else if (what == "settings")    // "settings more KEY", "settings advanced", "settings set TWEAK VALUE", "settings show KEY", "settings mount TURN", "settings mountlist FILE.png" (settings.h)
                m.playSettings(arg.section(' ', 0, 0), arg.section(' ', 1));
            else if (what == "hw")          // "hw select KEY", "hw click BUTTON", "hw field KEY VALUE", "hw more KEY", "hw reload" (hardware.h)
                m.playHardware(arg.section(' ', 0, 0), arg.section(' ', 1));
            else if (what == "close")       // the launcher's window closed, as by its close button (quit.h: the question, if any)
                m.close();
            else if (what == "grabmodal") {     // the question in front, its picture
                if (QWidget *d = QApplication::activeModalWidget())
                    d->grab().save(arg);
            } else if (what == "press") {     // the question in front: its button of that name
                if (QWidget *d = QApplication::activeModalWidget())
                    for (QAbstractButton *b : d->findChildren<QAbstractButton *>())
                        if (QString(b->text()).remove('&') == arg) {
                            b->click();
                            break;
                        }
            }
        });
    // SCRIBBLER_APPEARANCE_PLAY="SECONDS WHAT|...", for pictures of a change of appearance with windows open (appearance.h):
    // light, dark, system (for this run, not kept); menu (the first menu of the window in front, opened); tip TEXT (a tool tip on it);
    // size WxH (the windows that size)
    for (const QString &step : envValue("APPEARANCE_PLAY").split('|', Qt::SkipEmptyParts))
        QTimer::singleShot(int(step.section(' ', 0, 0).toDouble() * 1000), &m, [step] {
            const QString what = step.section(' ', 1, 1);
            QMainWindow *front = nullptr;
            for (QWidget *w : QApplication::topLevelWidgets())
                if (auto *mw = qobject_cast<QMainWindow *>(w); mw && mw->isVisible())
                    front = mw;
            appearance::Mode mode = appearance::Mode::System;
            if (appearance::parseMode(what, &mode))
                appearance::Controller::get()->setForRun(mode, QStringLiteral("SCRIBBLER_APPEARANCE_PLAY"));
            else if (what == "menu" && front && !front->menuBar()->actions().isEmpty())
                if (QMenu *menu = front->menuBar()->actions().first()->menu())
                    menu->popup(front->mapToGlobal(QPoint(8, front->menuBar()->height())));
            if (what == "size")
                for (QWidget *w : QApplication::topLevelWidgets())
                    if (qobject_cast<QMainWindow *>(w) && w->isVisible())
                        w->resize(step.section(' ', 2).section('x', 0, 0).toInt(), step.section(' ', 2).section('x', 1).toInt());
            if (what == "tip" && front)
                QToolTip::showText(front->mapToGlobal(QPoint(front->width() / 2, front->height() / 3)), step.section(' ', 2), front);
        });
    // SCRIBBLER_CLOSE_AFTER="SECONDS BUTTON" closes the launcher's window after
    // that time and presses the button of that name in the question that follows.
    if (envSet("CLOSE_AFTER")) {
        const QString plan = envValue("CLOSE_AFTER");
        const int ms = int(plan.section(' ', 0, 0).toDouble() * 1000);
        QTimer::singleShot(ms + 1200, [plan] {
            if (QWidget *d = QApplication::activeModalWidget())
                for (QAbstractButton *b : d->findChildren<QAbstractButton *>())
                    if (QString(b->text()).remove('&') == plan.section(' ', 1)) {
                        b->click();
                        break;
                    }
        });
        QTimer::singleShot(ms, [&m] { m.close(); });
    }

    // --show PRINTER: with that printer's window open (a printer started from the command line
    // has no window of its own);  --start PRINTER: switch it on first, as the Start button does;
    // --close PRINTER: close (hide) that printer's window, the printer left as it is (running or off)
    // --selftest OUT.png [PRINTER [TAB]]: the manager's picture (after SCRIBBLER_SELFTEST_SECONDS, else 3.5;
    // TAB: its number or its name)
    // --selftest-window PRINTER OUT.png [SECONDS [X Y]]: a printer's window (the printer is not started)
    const QStringList args = cli;
    if (envSet("WIZARD_PLAY"))
        m.wizardDrive(envValue("WIZARD_PLAY"), envValue("WIZARD_SHOTS"));
    if ((args.value(1) == "--show" || args.value(1) == "--start" || args.value(1) == "--close") && args.size() >= 3) {
        request(args[1], args[2]);
    } else if (args.value(1) == "--selftest" && args.size() >= 3) {
        m.quiet = true;
        if (args.size() >= 4)
            m.selectId(args[3]);
        QTimer::singleShot(900, [&] {
            bool number = false;
            const int tab = args.value(4, "0").toInt(&number);
            number ? m.showTab(tab) : m.showTab(args.value(4));
        });
        // (SCRIBBLER_UPDATE_GRAB=FILE.png: the hardware update's "What changes" sheet too, opened after 2 s)
        if (envSet("UPDATE_GRAB"))
            QTimer::singleShot(2000, [&] { m.openUpdateSheet(); });
        QTimer::singleShot(envSet("SELFTEST_SECONDS") ? int(envValue("SELFTEST_SECONDS").toDouble() * 1000) : 3500, [&] { QApplication::exit(m.grab().save(args[2]) ? 0 : 1); });
    } else if (args.value(1) == "--selftest-new" && args.size() >= 3) {      // the dialog for a new printer
        auto *d = new NewPrinterDialog(&m);
        d->show();
        // SCRIBBLER_NEW_PLAY="SECONDS WHAT ARG|...": model ID (a firmware line's too), boot LOADER, name TEXT, developer on|off, dial print|hardware NAME, advanced on|off,
        // set KEY VALUE, make; grab FILE.png (the dialog), prefs FILE.png (the Preferences dialog's picture);
        // with it, the program ends after SECONDS (the 4th argument, else 1.5)
        for (const QString &step : envValue("NEW_PLAY").split('|', Qt::SkipEmptyParts))
            QTimer::singleShot(int(step.section(' ', 0, 0).toDouble() * 1000), d, [d, step] {
                const QString what = step.section(' ', 1, 1), arg = step.section(' ', 2);
                if (what == "grab")
                    d->grab().save(arg);
                else if (what == "prefs") {
                    PreferencesDialog p(d);
                    p.show();
                    p.adjustSize();
                    QApplication::processEvents();
                    p.grab().save(arg);
                } else
                    d->play(what, arg);
            });
        // (a "make" that ends - the printer made, or the dialog closed - ends the program too, saying so)
        QObject::connect(d, &QDialog::finished, [d](int r) {
            printf("new: %s %s\n", r == QDialog::Accepted ? "made" : "closed", qPrintable(d->made));
            fflush(stdout);
            QTimer::singleShot(200, [] { QApplication::exit(0); });
        });
        QTimer::singleShot(int(args.value(3, "1.5").toDouble() * 1000), [&, d] { QApplication::exit(d->grab().save(args[2]) ? 0 : 1); });
    } else if (args.value(1) == "--selftest-wizard" && args.size() >= 4) {
        // --selftest-wizard OUT.png SCENE [STATE [SECONDS]]: the wizard's step (welcome, host, pick, fw, ready, done) as
        // SCRIBBLER_WIZARD_FIXTURE's JSON has it; nothing is fetched or made
        m.quiet = true;
        const QStringList size = envValue("WINDOW").split('x');     // (SCRIBBLER_WINDOW=WxH, else 1400 x 880)
        m.resize(size.size() == 2 ? size[0].toInt() : 1400, size.size() == 2 ? size[1].toInt() : 880);
        QTimer::singleShot(400, [&] { m.wizardPlay(args[3], args.value(4)); });
        QTimer::singleShot(int(args.value(5, "1.5").toDouble() * 1000), [&] { QApplication::exit(m.grab().save(args[2]) ? 0 : 1); });
    } else if (args.value(1) == "--selftest-window" && args.size() >= 4) {
        m.quiet = true;
        PrinterWindow *w = m.openWindow(args[2]);
        w->quiet = true;
        if (envSet("VIEW"))    // the machine's picture from that view (0 corner, 1 front, 2 top)
            QTimer::singleShot(1500, [w] { w->lookFrom(envInt("VIEW")); });
        // SCRIBBLER_CAMERA="X Y Z DISTANCE AZIMUTH ELEVATION": the 3D view from there (a point on the bed, mm; radians)
        if (envSet("CAMERA"))
            QTimer::singleShot(1700, [w] {
                const QStringList c = envValue("CAMERA").split(' ', Qt::SkipEmptyParts);
                if (c.size() == 6)
                    w->lookAt(QVector3D(c[0].toFloat(), c[1].toFloat(), c[2].toFloat()), c[3].toFloat(), c[4].toFloat(), c[5].toFloat());
            });
        // SCRIBBLER_PAGE=console|shell: with that page in front. SCRIBBLER_TERM_PLAY="SECONDS WHAT ARG|...":
        // things done to its terminal at those moments (`PrinterWindow::play`: type, size, scroll, page, grab)
        if (envSet("PAGE"))
            QTimer::singleShot(200, [w] { w->showPage(envValue("PAGE")); });
        for (const QString &step : envValue("TERM_PLAY").split('|', Qt::SkipEmptyParts))
            QTimer::singleShot(int(step.section(' ', 0, 0).toDouble() * 1000), [w, step] { w->play(step.section(' ', 1, 1), step.section(' ', 2)); });
        if (args.size() >= 7)       // ... X Y: with a touch there, a second and a half after the start
            QTimer::singleShot(1500, [&, w] { w->tap(args[5].toDouble(), args[6].toDouble()); });
        // SCRIBBLER_WINDOW=WxH: the window that size; SCRIBBLER_GRAB=view: the picture of the 3D view alone
        const QStringList size = envValue("WINDOW").split('x');
        if (size.size() == 2)
            w->resize(size[0].toInt(), size[1].toInt());
        // SCRIBBLER_VIEW_SIZE=WxH: the 3D view at least that large (its panel is narrow otherwise)
        const QStringList viewSize = envValue("VIEW_SIZE").split('x');
        if (viewSize.size() == 2)
            w->viewSize(viewSize[0].toInt(), viewSize[1].toInt());
        QTimer::singleShot(int(args.value(4, "4").toDouble() * 1000), [&, w] {
            const bool view = envValue("GRAB") == "view";
            QApplication::exit((view ? w->viewPicture().save(args[3]) : w->grab().save(args[3])) ? 0 : 1);
        });
    }
    const int status = app.exec();
    nvm_keep_running();
    return status;
}
