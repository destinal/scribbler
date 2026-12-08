// "Measure this computer's timing": runs `scribbler timing --emulators` as the window runs a
// printer - a program of its own, started by this one - and shows what it writes, to copy or
// save. What a program is given for its waits depends on who started it (on macOS above all:
// a program started from a terminal and one started by an application are timed differently),
// so the numbers that count for a printer are the ones measured from here.
#pragma once
#include <QtWidgets>
#include <QProcess>

// The command line tool: beside this program (in a macOS bundle and in the packages), or in the
// source tree's host/target/release when this is a build from source.
inline QString timingTool()
{
    const QString dir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QString file = QStringLiteral("scribbler.exe");
#else
    const QString file = QStringLiteral("scribbler");
#endif
    for (const QString &p : { dir + "/scribbler-cli", dir + "/" + file, dir + "/../../host/target/release/" + file, dir + "/../../../../../host/target/release/" + file }) {
        if (QFileInfo(p).isFile() && QFileInfo(p).canonicalFilePath() != QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath())
            return p;
    }
    return QString();
}

// The table is made to be sent with a report: this user's home folder (which has the login name
// in it) is written "~" wherever it appears, in the program's own line and in what the tool says.
inline QString withoutHome(QString text)
{
    const QString home = QDir::homePath();
    if (home.size() > 1) {      // (not "/", should a user have that)
        text.replace(QDir::toNativeSeparators(home), QStringLiteral("~"));
        text.replace(home, QStringLiteral("~"));
        const QString real = QFileInfo(home).canonicalFilePath();      // (a home behind a link)
        if (real.size() > 1 && real != home)
            text.replace(real, QStringLiteral("~"));
    }
    return text;
}

class TimingDialog : public QDialog
{
public:
    // saveTo: write the table there when done and close (the window started with --timing FILE)
    explicit TimingDialog(QWidget *parent = nullptr, const QString &saveTo = QString()) : QDialog(parent), saveTo(saveTo)
    {
        setWindowTitle(tr("This computer's timing"));
        resize(1100, 640);
        auto *l = new QVBoxLayout(this);
        note = new QLabel(tr("Measuring how precisely this computer times short waits, and two idle controller-chip emulators. This takes a minute or two (longer on macOS)…"));
        note->setWordWrap(true);
        l->addWidget(note);
        text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        l->addWidget(text, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        auto *copy = buttons->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
        auto *save = buttons->addButton(tr("Save…"), QDialogButtonBox::ActionRole);
        l->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(copy, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(withoutHome(text->toPlainText())); });
        connect(save, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getSaveFileName(this, tr("Save the timing table"), QDir::homePath() + "/scribbler-timing.txt");
            if (!f.isEmpty())
                write(f);
        });

        const QString tool = timingTool();
        if (tool.isEmpty()) {
            finish(tr("The command-line tool was not found next to this program."));
            return;
        }
        run = new QProcess(this);
        run->setProcessChannelMode(QProcess::MergedChannels);
        connect(run, &QProcess::readyRead, this, [this] {
            text->moveCursor(QTextCursor::End);
            text->insertPlainText(withoutHome(QString::fromUtf8(run->readAll())));
            text->moveCursor(QTextCursor::End);
        });
        connect(run, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart)
                finish(tr("The command-line tool failed to start."));
        });
        connect(run, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
            finish(code == 0 ? tr("Done. This was run from this window, the same way a printer's emulators are started. When reporting a slow printer, include this table.")
                             : tr("The measurement ended with an error (see the last lines)."));
        });
        text->appendPlainText(tr("(started from the window: %1, in foreground: %2)\n").arg(withoutHome(QCoreApplication::applicationFilePath()), QGuiApplication::applicationState() == Qt::ApplicationActive ? "yes" : "no"));
        run->start(tool, { "timing", "--emulators", "--seconds", "6" });
    }
    ~TimingDialog() override
    {
        if (run && run->state() != QProcess::NotRunning) {
            run->kill();
            run->waitForFinished(3000);
        }
    }

private:
    void write(const QString &file)
    {
        QFile f(file);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(withoutHome(text->toPlainText()).toUtf8());      // (a path the tool wrote in two pieces: here whole)
    }
    void finish(const QString &said)
    {
        note->setText(said);
        if (!saveTo.isEmpty()) {
            text->appendPlainText(tr("(in foreground at the end: %1)").arg(QGuiApplication::applicationState() == Qt::ApplicationActive ? "yes" : "no"));
            write(saveTo);
            QTimer::singleShot(0, this, [this] { done(0); });
        }
    }

    QString saveTo;
    QLabel *note;
    QPlainTextEdit *text;
    QProcess *run = nullptr;
};
