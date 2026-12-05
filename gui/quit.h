// What becomes of the running printers when the launcher quits (the owner's choice, 2026-12-05:
// "ask on quit"). Closed by a person with printers running, it asks: leave them running, stop
// them and quit, or cancel - with "Do this every time", kept as the Preferences' choice (Ask /
// Leave running / Stop). Ended with nobody to ask - the session's end, SIGTERM / SIGINT / SIGHUP
// (a service's restart, a kill, a closed terminal) - nothing is asked: the kept choice is
// followed, and with none (Ask) the printers are LEFT RUNNING - a lost print is the worse mistake.
//
// A printer left running runs in processes of its own, out of the launcher's group and cgroup
// (host/core detach.rs); the next launcher finds it running and shows it as any other. Only with
// "Stop" chosen for every time is a printer the launcher starts tied to it (nvm_tie_starts), so
// that a crash or kill of the launcher stops it too, as its user asked.
#pragma once
#include "widgets.h"
#include <atomic>
#include <cstring>
#include <memory>
#include <thread>
#ifdef Q_OS_UNIX
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace quitting {

enum class Choice { Ask, Leave, Stop };

inline Choice remembered()
{
    const QString v = QSettings().value("preferences/on-quit").toString();
    return v == QLatin1String("leave") ? Choice::Leave : v == QLatin1String("stop") ? Choice::Stop : Choice::Ask;
}

// Kept, and the core told whether printers started from now on are tied to this program
inline void remember(Choice c)
{
    QSettings().setValue("preferences/on-quit", c == Choice::Leave ? "leave" : c == Choice::Stop ? "stop" : "ask");
    nvm_tie_starts(c == Choice::Stop ? 1 : 0);
}

// With nobody to ask: the kept choice; with none, left running
inline Choice unattended()
{
    const Choice c = remembered();
    return c == Choice::Ask ? Choice::Leave : c;
}

struct Printer
{
    QString id, name;
};

// The printers of this work folder that run now, as the core sees them (not the list's last look)
inline QList<Printer> runningNow()
{
    QList<Printer> out;
    const QJsonArray ms = take(nvm_machines_json())["machines"].toArray();
    for (const auto &v : ms) {
        const QJsonObject m = v.toObject();
        if (m["running"].toBool()) {
            Printer p;
            p.id = m["id"].toString();
            p.name = m["name"].toString().isEmpty() ? p.id : m["name"].toString();
            out.append(p);
        }
    }
    return out;
}

// Switches them off, each on a thread of its own (a stop sends its emulators "quit" at once, then
// waits until they are gone). Returns when all are off or after `ms`; with a window to show it
// in (`parent`), a progress dialog meanwhile.
inline void stopAll(const QList<Printer> &printers, int ms, QWidget *parent)
{
    auto left = std::make_shared<std::atomic<int>>(int(printers.size()));
    for (const Printer &p : printers) {
        const QByteArray i = p.id.toUtf8();
        std::thread([i, left] {
            take(nvm_stop_json(i.constData()));
            left->fetch_sub(1);
        }).detach();
    }
    std::unique_ptr<QProgressDialog> shown;
    if (parent) {
        shown.reset(new QProgressDialog(printers.size() == 1 ? QObject::tr("Stopping \"%1\"…").arg(printers[0].name)
                                                             : QObject::tr("Stopping %1 printers…").arg(printers.size()),
                                        QString(), 0, int(printers.size()), parent));
        shown->setWindowModality(Qt::WindowModal);
        shown->setMinimumDuration(0);
        shown->setCancelButton(nullptr);
        shown->setValue(0);
    }
    QElapsedTimer t;
    t.start();
    while (left->load() > 0 && t.elapsed() < ms) {
        if (shown)
            shown->setValue(int(printers.size()) - left->load());
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
        QThread::msleep(20);
    }
}

// The question: "N printers are running", each with what it does now (its job, as its network
// says), and Leave them running / Stop them and quit / Cancel. "Leave" is the default while any
// printer prints or is not known not to; "Stop" once every one has said it does not print.
class QuitDialog : public QDialog
{
public:
    QuitDialog(const QList<Printer> &printers, QWidget *parent) : QDialog(parent), left(int(printers.size()))
    {
        setWindowTitle(tr("Quit scribbler"));
        setObjectName("quit-dialog");
        auto *l = new QVBoxLayout(this);
        auto *top = new QHBoxLayout;
        auto *icon = new QLabel;
        icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxQuestion).pixmap(40, 40));
        icon->setAlignment(Qt::AlignTop);
        top->addWidget(icon);
        auto *head = new QLabel(printers.size() == 1 ? tr("1 printer is running") : tr("%1 printers are running").arg(printers.size()));
        QFont f = head->font();
        f.setBold(true);
        f.setPointSizeF(f.pointSizeF() * 1.15);
        head->setFont(f);
        top->addWidget(head, 1);
        l->addLayout(top);
        list = new QTreeWidget;
        list->setHeaderLabels({tr("Printer"), tr("Now")});
        list->setRootIsDecorated(false);
        list->setSelectionMode(QAbstractItemView::NoSelection);
        list->setFocusPolicy(Qt::NoFocus);
        for (const Printer &p : printers) {
            auto *it = new QTreeWidgetItem(list, {p.name, tr("asking…")});
            it->setToolTip(0, p.id);
        }
        list->resizeColumnToContents(0);
        list->setColumnWidth(0, qMax(list->columnWidth(0) + 24, 160));
        list->setMaximumHeight(qMin(60 + 26 * int(printers.size()), 260));
        l->addWidget(list);
        auto *say = new QLabel(tr("Left running, they go on without the launcher: the next time it is opened they are in its list again, "
                                  "with their screens, logs and Power off. Stopped, each is switched off as with Power off - "
                                  "a print in progress is lost."));
        say->setWordWrap(true);
        l->addWidget(say);
        every = new QCheckBox(tr("Do this every time (Preferences can change it)"));
        every->setObjectName("quit-every-time");
        l->addWidget(every);
        auto *bb = new QDialogButtonBox;
        leave = bb->addButton(tr("Leave them running"), QDialogButtonBox::AcceptRole);
        stop = bb->addButton(tr("Stop them and quit"), QDialogButtonBox::DestructiveRole);
        bb->addButton(QDialogButtonBox::Cancel);
        leave->setDefault(true);
        leave->setFocus();
        connect(leave, &QPushButton::clicked, this, [this] { choose(Choice::Leave); });
        connect(stop, &QPushButton::clicked, this, [this] { choose(Choice::Stop); });
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
        l->addWidget(bb);
        setMinimumWidth(520);
        for (int k = 0; k < printers.size(); k++)
            ask(k, printers[k].id);
    }

    Choice choice() const { return chosen; }
    bool everyTime() const { return every->isChecked(); }

private:
    void choose(Choice c)
    {
        chosen = c;
        accept();
    }

    // what the printer does now, as its network says (the job's state)
    void ask(int row, const QString &id)
    {
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_lan_json(i.constData(), "status", "")); }, [this, row](const QJsonObject &r) {
            const QJsonObject j = r["job"].toObject();
            const QString st = r["ok"].toBool() ? j["state"].toString() : QString();
            QString text;
            if (st == QLatin1String("printing") || st == QLatin1String("paused")) {
                printing = true;
                text = (st == QLatin1String("paused") ? tr("Print paused") : tr("Printing"));
                if (!j["file"].toString().isEmpty())
                    text += tr(": %1, %2 %").arg(j["file"].toString()).arg(j["progress"].toDouble(), 0, 'f', 0);
            } else if (st.isEmpty()) {
                unknown = true;
                text = tr("whether it prints is not known (nothing answers on its network)");
            } else {
                static const QHash<QString, QString> names = {{"idle", tr("No print")}, {"finished", tr("Print finished")},
                                                              {"failed", tr("Print failed")}, {"stopped", tr("Print stopped")}};
                text = names.value(st, st);
            }
            if (QTreeWidgetItem *it = list->topLevelItem(row))
                it->setText(1, text);
            // every one known not to print: Stop is the default; else Leave stays it
            if (--left == 0 && !printing && !unknown)
                stop->setDefault(true);
        });
    }

    QTreeWidget *list;
    QCheckBox *every;
    QPushButton *leave, *stop;
    Choice chosen = Choice::Ask;
    int left;
    bool printing = false, unknown = false;
};

#ifdef Q_OS_UNIX
// SIGTERM, SIGINT and SIGHUP, which end a Qt program at once by default (no quit, no word to its
// printers), are taken to the window's thread instead (a pipe the handler writes a byte into).
// SIGPIPE is ignored: a write to a printer's tie whose run has ended must not end the launcher.
class EndSignals : public QObject
{
public:
    EndSignals(std::function<void(int)> then, QObject *parent) : QObject(parent), then(std::move(then))
    {
        std::signal(SIGPIPE, SIG_IGN);
        if (::pipe(fds()) != 0)
            return;
        for (int k = 0; k < 2; k++) {
            ::fcntl(fds()[k], F_SETFD, FD_CLOEXEC);     // (not handed down to the printers' runs)
            ::fcntl(fds()[k], F_SETFL, ::fcntl(fds()[k], F_GETFL) | O_NONBLOCK);
        }
        auto *n = new QSocketNotifier(fds()[0], QSocketNotifier::Read, this);
        connect(n, &QSocketNotifier::activated, this, [this] {
            char c = 0;
            while (::read(fds()[0], &c, 1) == 1)
                if (this->then)
                    this->then(int(c));
        });
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = &EndSignals::caught;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        for (int s : {SIGTERM, SIGINT, SIGHUP})
            sigaction(s, &sa, nullptr);
    }

    static const char *name(int s) { return s == SIGTERM ? "SIGTERM" : s == SIGINT ? "SIGINT" : s == SIGHUP ? "SIGHUP" : "a signal"; }

private:
    static int *fds()
    {
        static int f[2] = {-1, -1};
        return f;
    }
    static void caught(int s)
    {
        const char c = char(s);
        if (::write(fds()[1], &c, 1) < 0) {
        }
    }
    std::function<void(int)> then;
};
#endif

} // namespace quitting
