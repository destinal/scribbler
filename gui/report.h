// "Export printer report…" (DESIGN crashvis 3.7): one zip to attach to a bug report - versions,
// the hardware file and settings, the logs, the chips' states and crash reports - with private
// details taken out (redact.rs). Every file is listed before anything is saved, with its size,
// what it is and how many private details were taken out of it; a click shows the file as it will
// be saved, the stand-ins marked. The four boxes leave a group out. Save… asks where (the
// Documents folder first) and writes the zip in one step. All of it is the core's
// (nvm_report_json: preview, file, write): what is shown is what is saved.
#pragma once
#include <cmath>
#include "shell.h"
#include "widgets.h"

class ReportDialog : public QDialog
{
public:
    // done: what was saved, for the window's status line, and the zip's path
    using Done = std::function<void(const QString &, const QString &)>;

    // one dialog per printer: shown again if it is open
    static ReportDialog *showFor(const QString &printer, const QString &title, QWidget *parent, Done done)
    {
        static QHash<QString, QPointer<ReportDialog>> all;
        ReportDialog *d = all.value(printer);
        if (!d) {
            d = new ReportDialog(printer, title, parent);
            d->setAttribute(Qt::WA_DeleteOnClose);
            all.insert(printer, d);
        }
        d->done = std::move(done);
        d->show();
        d->raise();
        d->activateWindow();
        return d;
    }

    // for the self-test's pictures: "select NAME" (a file shown), "grab FILE.png"
    void play(const QString &what, const QString &arg)
    {
        if (what == "select") {
            for (int i = 0; i < files->topLevelItemCount(); i++)
                if (files->topLevelItem(i)->data(0, Qt::UserRole).toString() == arg)
                    files->setCurrentItem(files->topLevelItem(i));
        } else if (what == "grab") {
            grab().save(arg);
        } else if (what == "write") {       // as Save..., to the file given, without the file dialog
            write(arg);
        }
    }

private:
    ReportDialog(const QString &printer, const QString &title, QWidget *parent) : QDialog(parent), id(printer)
    {
        const shell::Look l = shell::look();
        setWindowTitle(tr("Export a report of \"%1\"").arg(title.isEmpty() ? printer : title));
        setStyleSheet(shell::sheet(l));
        resize(1000, 640);
        auto *v = new QVBoxLayout(this);
        v->setSpacing(10);
        auto *lead = new QLabel(tr("One zip file to attach to a bug report: versions, the hardware file and settings, the logs, the chips' states and crash reports. "
                                   "The programs themselves and the printer's storage are not in it. Private details are taken out: your user name and home folder, "
                                   "serial numbers, MAC addresses, Wi-Fi names and passwords, tokens and keys, addresses on your network."));
        lead->setWordWrap(true);
        v->addWidget(lead);
        auto *boxes = new QHBoxLayout;
        boxes->setSpacing(18);
        const QList<QPair<QString, QString>> names = {{"logs", tr("Logs (each capped)")}, {"hardware", tr("Hardware file and settings")},
                                                      {"chips", tr("Chips and crash reports")}, {"messages", tr("Klipper's messages")}};
        for (const auto &n : names) {
            auto *c = new QCheckBox(n.second);
            c->setChecked(true);
            c->setProperty("group", n.first);
            connect(c, &QCheckBox::toggled, this, [this] { preview(false); });
            groups << c;
            boxes->addWidget(c);
        }
        boxes->addStretch(1);
        v->addLayout(boxes);

        auto *split = new QSplitter;
        split->setChildrenCollapsible(false);
        auto *left = new QWidget;
        auto *ll = new QVBoxLayout(left);
        ll->setContentsMargins(0, 0, 0, 0);
        files = new QTreeWidget;
        files->setAccessibleName(tr("The files in the zip"));
        files->setRootIsDecorated(false);
        files->setHeaderLabels({tr("In the zip"), tr("Size"), tr("What it is"), tr("Private")});
        files->header()->setStretchLastSection(false);
        files->header()->setSectionResizeMode(0, QHeaderView::Interactive);     // (as wide as its names, up to about half: shown())
        files->setTextElideMode(Qt::ElideMiddle);
        files->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        files->header()->setSectionResizeMode(2, QHeaderView::Stretch);
        files->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        files->setMinimumWidth(380);
        ll->addWidget(files, 1);
        sums = new QLabel;
        sums->setWordWrap(true);
        sums->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        ll->addWidget(sums);
        left->setMinimumWidth(540);         // (its names, sizes, what each is and what was taken out)
        split->addWidget(left);
        auto *right = new QWidget;
        auto *rl = new QVBoxLayout(right);
        rl->setContentsMargins(0, 0, 0, 0);
        auto *rh = new QHBoxLayout;
        fileName = new QLabel;
        fileName->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        QFont bf = fileName->font();
        bf.setBold(true);
        fileName->setFont(bf);
        rh->addWidget(fileName, 1);
        auto *how = new QLabel(tr("as it will be saved · taken out: highlighted"));
        how->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        rh->addWidget(how);
        rl->addLayout(rh);
        text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        text->setPlaceholderText(tr("Click a file to see it as it will be saved."));
        rl->addWidget(text, 1);
        kinds = new QLabel;
        kinds->setWordWrap(true);
        kinds->setStyleSheet(QStringLiteral("color: %1;").arg(l.softer.name()));
        rl->addWidget(kinds);
        split->addWidget(right);
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 2);
        v->addWidget(split, 1);
        auto *warn = new QLabel(tr("scribbler takes out what it knows to look for. Look through the files before you share the report: something private in a file name or a G-code comment would not be found."));
        warn->setWordWrap(true);
        warn->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 7px 10px; }").arg(l.noteBack.name(), l.noteText.name(), l.noteLine.name()));
        v->addWidget(warn);
        auto *foot = new QHBoxLayout;
        auto *copyList = new QPushButton(tr("Copy the list"));
        copyList->setProperty("shell", "plain");
        foot->addWidget(copyList);
        foot->addStretch(1);
        auto *cancel = new QPushButton(tr("Cancel"));
        cancel->setProperty("shell", "plain");
        foot->addWidget(cancel);
        save = new QPushButton(tr("Save…"));
        save->setProperty("shell", "main");
        save->setEnabled(false);
        foot->addWidget(save);
        v->addLayout(foot);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(save, &QPushButton::clicked, this, [this] { saveAs(); });
        connect(copyList, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(listText()); });
        connect(files, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *it) {
            if (it)
                showFile(it->data(0, Qt::UserRole).toString());
        });
        preview(true);
    }

    static QString bytesText(double bytes)
    {
        if (bytes >= 1e6)
            return tr("%1 MB").arg(bytes / 1e6, 0, 'f', 1);
        if (bytes >= 1e3)
            return tr("%1 KB").arg(qMax(1.0, std::round(bytes / 1e3)), 0, 'f', 0);
        return tr("%1 bytes").arg(bytes, 0, 'f', 0);
    }

    QJsonObject chosenGroups() const
    {
        QJsonObject g;
        for (QCheckBox *c : groups)
            g[c->property("group").toString()] = c->isChecked();
        return g;
    }

    // SCRIBBLER_REPORT_FIXTURE=DIR (the self-test's): DIR/report-preview.json and DIR/report-file.json (crashvis fixtures) stand for the core's answers
    static QJsonObject fixture(const char *name)
    {
        QFile f(QDir(envValue("REPORT_FIXTURE")).filePath(QString::fromLatin1(name)));
        if (!envSet("REPORT_FIXTURE") || !f.open(QIODevice::ReadOnly))
            return QJsonObject();
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        o["ok"] = true;
        return o;
    }

    void preview(bool first)
    {
        save->setEnabled(false);
        files->clear();
        text->clear();
        fileName->clear();
        kinds->clear();
        sums->setText(tr("Gathering the files and taking private details out…"));
        setCursor(Qt::BusyCursor);
        if (envSet("REPORT_FIXTURE")) {
            QTimer::singleShot(0, this, [this] { shown(fixture("report-preview.json")); });
            return;
        }
        const QByteArray i = id.toUtf8(),
                         j = QJsonDocument(QJsonObject{{"op", "preview"}, {"groups", chosenGroups()}, {"refresh", first}, {"client", client()}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_report_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) { shown(r); });
    }

    void shown(const QJsonObject &r)
    {
        unsetCursor();
        const shell::Look l = shell::look();
        if (!r["ok"].toBool()) {
            sums->setText(tr("The report could not be put together: %1").arg(r["error"].toString()));
            return;
        }
        last = r;
        defaultName = r["default_name"].toString();
        const QJsonArray fs = r["files"].toArray();
        for (const QJsonValue &v : fs) {
            const QJsonObject f = v.toObject();
            QString what = f["what"].toString();
            if (!f["cut"].toString().isEmpty())
                what += QStringLiteral(": ") + f["cut"].toString();
            auto *it = new QTreeWidgetItem(files, {f["name"].toString(), bytesText(f["bytes"].toDouble()), what, QString()});
            it->setData(0, Qt::UserRole, f["name"].toString());
            it->setFont(0, QFontDatabase::systemFont(QFontDatabase::FixedFont));
            it->setToolTip(0, f["name"].toString());
            it->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
            it->setForeground(2, l.soft);
            it->setToolTip(2, what);
            const int out = f["taken_out"].toInt();
            if (out) {
                it->setText(3, tr("%1 taken out").arg(out));
                it->setForeground(3, l.waitText);
                it->setBackground(3, l.waitBack);
                QStringList t;
                const QJsonObject k = f["kinds"].toObject(), names = r["kinds"].toObject();
                for (auto x = k.begin(); x != k.end(); ++x)
                    t << QStringLiteral("%1: %2").arg(names[x.key()].toString(x.key())).arg(x.value().toInt());
                it->setToolTip(3, t.join('\n'));
            }
        }
        files->resizeColumnToContents(0);
        files->setColumnWidth(0, qMin(files->columnWidth(0), qMax(files->viewport()->width(), 520) * 45 / 100));
        QString s = tr("%n file(s), %1, about %2 packed. Click a file to see it as it will be saved.", nullptr, int(fs.size()))
                        .arg(bytesText(r["bytes"].toDouble()), bytesText(r["packed_estimate"].toDouble()));
        for (const QJsonValue &n : r["notes"].toArray())
            s += QStringLiteral("\n") + n.toString();
        // what could not go in (a log not found, Klipper's messages while the printer is off)
        for (const QJsonValue &v : r["missing"].toArray()) {
            const QJsonObject m = v.toObject();
            s += QStringLiteral("\n") + tr("Not in it: %1 - %2").arg(m["name"].toString(), m["why"].toString());
        }
        sums->setText(s);
        // in all the files: so many of each kind (never the values)
        QStringList said;
        const QJsonObject all = r["taken_out"].toObject(), names = r["kinds"].toObject();
        for (auto x = all.begin(); x != all.end(); ++x)
            if (x.value().toInt())
                said << QStringLiteral("%1 %2").arg(x.value().toInt()).arg(names[x.key()].toString(x.key()));
        kindsAll = said.isEmpty() ? tr("Nothing private was found in the files.")
                                  : tr("Taken out, in all the files: %1. The same thing always gets the same stand-in (<lan-ip-1> is one address everywhere), so the logs still line up. The real values are not written anywhere.").arg(said.join(QStringLiteral(", ")));
        kinds->setText(kindsAll);
        save->setEnabled(!fs.isEmpty());
        if (files->topLevelItemCount())
            files->setCurrentItem(nullptr);
    }

    void showFile(const QString &name)
    {
        fileName->setText(name);
        text->setPlainText(tr("Reading…"));
        if (envSet("REPORT_FIXTURE")) {
            QJsonObject f = fixture("report-file.json");
            f["name"] = name;
            QTimer::singleShot(0, this, [this, f] { fileShown(f); });
            return;
        }
        const QByteArray i = id.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "file"}, {"name", name}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_report_json(i.constData(), j.constData())); }, [this, name](const QJsonObject &r) {
            if (name == fileName->text())
                fileShown(r);
        });
    }

    void fileShown(const QJsonObject &r)
    {
        const shell::Look l = shell::look();
        text->clear();
        if (!r["ok"].toBool()) {
            text->setPlainText(r["error"].toString());
            return;
        }
        QTextCursor c(text->document());
        QTextCharFormat plain, marked;
        marked.setBackground(l.waitBack);
        marked.setForeground(l.waitText);
        marked.setFontWeight(QFont::DemiBold);
        int n = 0;
        for (const QJsonValue &v : r["segments"].toArray()) {
            const QJsonObject s = v.toObject();
            const bool standIn = s.contains("kind");
            c.insertText(s["t"].toString(), standIn ? marked : plain);
            n += standIn;
        }
        if (r["truncated"].toBool())
            c.insertText(QStringLiteral("\n") + tr("… (only the first 4 MB are shown here; the whole file is in the zip)"), plain);
        text->moveCursor(QTextCursor::Start);
        kinds->setText(n ? tr("%n place(s) taken out in this file. ", nullptr, n) + kindsAll : kindsAll);
    }

    QString listText() const
    {
        QStringList lines;
        for (int i = 0; i < files->topLevelItemCount(); i++) {
            const QTreeWidgetItem *it = files->topLevelItem(i);
            lines << QStringLiteral("%1  %2  %3%4").arg(it->text(0), it->text(1), it->text(2), it->text(3).isEmpty() ? QString() : QStringLiteral("  (") + it->text(3) + ')');
        }
        return lines.join('\n') + '\n';
    }

    void saveAs()
    {
        QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if (dir.isEmpty())
            dir = QDir::homePath();
        const QString to = QFileDialog::getSaveFileName(this, tr("Save the report"), QDir(dir).filePath(defaultName), tr("Zip files (*.zip)"));
        if (!to.isEmpty())
            write(to);
    }

    // which window wrote it, for the report's versions.txt
    static QJsonObject client()
    {
        return QJsonObject{{"gui", QStringLiteral(SCRIBBLER_VERSION)}, {"qt", QString::fromLatin1(qVersion())}};
    }

    void write(const QString &to)
    {
        save->setEnabled(false);
        setCursor(Qt::BusyCursor);
        const QByteArray i = id.toUtf8(),
                         j = QJsonDocument(QJsonObject{{"op", "write"}, {"to", QDir::toNativeSeparators(to)}, {"groups", chosenGroups()}, {"client", client()}}).toJson(QJsonDocument::Compact);
        async(this, [i, j] { return take(nvm_report_json(i.constData(), j.constData())); }, [this](const QJsonObject &r) {
            unsetCursor();
            save->setEnabled(true);
            if (!r["ok"].toBool()) {
                QMessageBox::warning(this, windowTitle(), tr("The report was not saved: %1").arg(r["error"].toString()));
                return;
            }
            const QString file = r["file"].toString();
            if (done)
                done(tr("Report saved: %1 (%2)").arg(QDir::toNativeSeparators(file), bytesText(r["bytes"].toDouble())), file);
            accept();
        });
    }

    QString id, defaultName, kindsAll;
    Done done;
    QJsonObject last;
    QList<QCheckBox *> groups;
    QTreeWidget *files;
    QLabel *sums, *fileName, *kinds;
    QPlainTextEdit *text;
    QPushButton *save;
};
