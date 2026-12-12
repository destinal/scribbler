// The printer's log files, one at a time: which log (Klipper's, the serial console's, each chip's
// emulator's, the start's ...), find in it (Enter: next, Shift+Enter: previous), follow its end
// while the printer runs, read it again. Over it, a note of what went wrong as far as the logs
// say: the last start's last trouble, Klipper's last error, and a chip that crashed in this run.
// In the manager's Logs tab and in the printer window's Logs page.
#pragma once
#include "widgets.h"
#include "shell.h"

class LogView : public QWidget
{
public:
    std::function<bool()> running;                  // the printer runs (the view follows the log only then)
    std::function<void(const QString &)> onReport;  // "Crash report": the report's file

    // startWith: the log chosen the first time ("klippy", "console" ...); else the first listed
    explicit LogView(const QString &startWith = QString(), QWidget *parent = nullptr) : QWidget(parent), firstLog(startWith)
    {
        const shell::Look look = shell::look();
        setStyleSheet(shell::sheet(look));
        auto *l = new QVBoxLayout(this);
        // what went wrong, as far as the logs say: the start's last trouble and Klipper's last error
        wrong = new QFrame;
        wrong->setObjectName(QStringLiteral("shellNote"));
        auto *wl = new QVBoxLayout(wrong);
        wl->setContentsMargins(14, 8, 14, 8);
        wl->setSpacing(2);
        for (int k = 0; k < 2; k++) {
            auto *row = new QHBoxLayout;
            row->setSpacing(10);
            wrongLine[k] = new shell::OneLine;
            wrongLine[k]->setColor(look.noteText);
            row->addWidget(wrongLine[k], 1);
            wrongShow[k] = new QPushButton(tr("Show"));
            wrongShow[k]->setProperty("shell", "notelink");
            wrongShow[k]->setStyleSheet(QStringLiteral("QPushButton { padding: 2px 0; }"));
            wrongShow[k]->setCursor(Qt::PointingHandCursor);
            connect(wrongShow[k], &QPushButton::clicked, this, [this, k] {
                jump = wrongText[k];
                const int at = which->findData(k ? "klippy" : "launch");
                if (which->currentIndex() == at)
                    jumpInLog();
                else
                    which->setCurrentIndex(at);
            });
            row->addWidget(wrongShow[k]);
            wl->addLayout(row);
        }
        // ... and why, where a chip crashed (the run's record): in red, with its crash report
        {
            auto *row = new QHBoxLayout;
            row->setSpacing(10);
            crashLine = new shell::OneLine;
            crashLine->setColor(look.badText);
            row->addWidget(crashLine, 1);
            crashShow = new QPushButton(tr("Crash report"));
            crashShow->setProperty("shell", "notelink");
            crashShow->setStyleSheet(QStringLiteral("QPushButton { padding: 2px 0; }"));
            crashShow->setCursor(Qt::PointingHandCursor);
            connect(crashShow, &QPushButton::clicked, this, [this] {
                if (onReport)
                    onReport(status.value(QLatin1String("chip_crash")).toObject()["report"].toString());
            });
            row->addWidget(crashShow);
            crashRow = new QWidget;
            row->setContentsMargins(0, 0, 0, 0);
            crashRow->setLayout(row);
            crashRow->hide();
            wl->addWidget(crashRow);
        }
        wrong->hide();
        l->addWidget(wrong);
        fine = new QLabel;
        fine->setEnabled(false);
        fine->hide();
        l->addWidget(fine);
        auto *row = new QHBoxLayout;
        which = new QComboBox;
        which->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        which->setAccessibleName(tr("Which log"));
        row->addWidget(which);
        find = new QLineEdit;
        find->setPlaceholderText(tr("Find in this log"));
        find->setAccessibleName(tr("Find in this log"));
        find->setClearButtonEnabled(true);
        find->setMaximumWidth(260);
        find->setToolTip(tr("Enter: next match; Shift+Enter: previous match"));
        find->installEventFilter(this);
        row->addWidget(find, 1);
        found = new QLabel;
        found->setEnabled(false);
        row->addWidget(found);
        follow = new QCheckBox(tr("Follow"));
        follow->setChecked(true);
        row->addWidget(follow);
        auto *again = new QPushButton(tr("Reload"));
        row->addWidget(again);
        hint = new shell::OneLine;
        hint->setColor(look.softer);
        row->addWidget(hint, 2);
        l->addLayout(row);
        text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        marks = new Marks(text->document());
        l->addWidget(text, 1);
        connect(which, &QComboBox::currentIndexChanged, this, [this] { readLog(); });
        connect(again, &QPushButton::clicked, this, [this] { readLog(); });
        connect(find, &QLineEdit::textChanged, this, [this] {
            findInLog(0);
            // (looking for something: in all of the log the library gives, not only the last lines shown otherwise)
            if (find->text().isEmpty() == deep)
                readLog();
        });
        connect(find, &QLineEdit::returnPressed, this, [this] { findInLog(1); });
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this] {
            if (isVisible() && follow->isChecked() && running && running() && find->text().isEmpty())
                readLog();
        });
        t->start(2500);
    }

    QLineEdit *findField() const { return find; }

    // The logs of printer `id`: their list, the one chosen read, and the note over them. Again for
    // the same printer: the list read again, the choice kept.
    void load(const QString &id)
    {
        if (id != printer) {
            printer = id;
            which->clear();
            status = QJsonObject();
            crashSeen.clear();
            wrong->hide();
            fine->hide();
        }
        listed = true;
        const QByteArray i = id.toUtf8();
        async(this, [i] { return take(nvm_logs_json(i.constData())); }, [this, id](const QJsonObject &r) {
            if (id != printer)
                return;
            const QString keep = which->count() ? which->currentData().toString() : firstLog;
            QSignalBlocker b(which);
            which->clear();
            for (const auto &v : r["logs"].toArray())
                which->addItem(v.toObject()["name"].toString(), v.toObject()["id"].toString());
            which->setCurrentIndex(qMax(0, which->findData(keep)));
            b.unblock();
            text->clear();
            raw.clear();
            readLog();
            readWrong();
        });
    }

    // The printer's status (nvm_status_json): a chip that crashes or runs again is said at once,
    // in the note and under Klipper's lines
    void setStatus(const QJsonObject &s)
    {
        status = s;
        const QJsonObject c = s["running"].toBool() ? s.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
        const QString seen = c["over"].isNull() ? c["chip"].toString() + QString::number(c["since"].toDouble()) : QString();
        if (seen == crashSeen)
            return;
        crashSeen = seen;
        if (listed && !printer.isEmpty()) {
            readWrong();
            readLog();
        }
    }

protected:
    // Shift+Enter in the find field: the match before
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == find && e->type() == QEvent::KeyPress) {
            auto *k = static_cast<QKeyEvent *>(e);
            if ((k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) && (k->modifiers() & Qt::ShiftModifier)) {
                findInLog(-1);
                return true;
            }
        }
        return QWidget::eventFilter(o, e);
    }

private:
    // A line of a log that says something went wrong
    static bool problem(const QString &line)
    {
        static const QRegularExpression bad(QStringLiteral("error|fail|shutdown|panic|cannot|could not|not found|refus|timed? ?out|unable|lost communication|traceback|exception|^!!"),
                                            QRegularExpression::CaseInsensitiveOption);
        // (Klipper lists the methods it offers, "shutdown_machine" among them: not trouble; nor are the
        // questions Creality's Klipper writes down whole, with every object's name in them)
        return bad.match(line).hasMatch() && !line.contains(QLatin1String("registering remote method")) && !line.contains(QLatin1String("webhooks:_handle_query"));
    }

    // a line of the view that is scribbler's annotation, not the log's (its block's user state)
    enum { ANNOTATION = 7001 };
    // the lines read while something is looked for: as many as the library gives
    enum { ALL_LINES = 60000 };

    // In a log: the lines that say something went wrong stand out, the rest is dimmed
    class Marks : public QSyntaxHighlighter
    {
    public:
        using QSyntaxHighlighter::QSyntaxHighlighter;

    protected:
        void highlightBlock(const QString &line) override
        {
            const shell::Look l = shell::look();
            QTextCharFormat f;
            if (currentBlock().userState() == ANNOTATION) {     // (scribbler's line under one of Klipper's: not in the log itself)
                f.setForeground(l.badText);
                f.setBackground(l.badBack);
                f.setFontItalic(true);
            } else if (problem(line)) {
                f.setForeground(l.waitText);
                f.setFontWeight(QFont::DemiBold);
            } else {
                f.setForeground(l.soft);
            }
            setFormat(0, int(line.size()), f);
        }
    };

    // The text of the field in the log: every place marked, one of them the place the view is at.
    // step: 0 the first from where the view is, 1 the next, -1 the one before
    void findInLog(int step)
    {
        const QString want = find->text();
        QList<QTextEdit::ExtraSelection> sel;
        found->clear();
        if (want.isEmpty()) {
            text->setExtraSelections(sel);
            return;
        }
        const shell::Look l = shell::look();
        QTextDocument *doc = text->document();
        QList<QTextCursor> places;
        for (QTextCursor c = doc->find(want, 0); !c.isNull() && places.size() < 2000; c = doc->find(want, c))
            if (c.block().userState() != ANNOTATION)        // (scribbler's own lines are not the log's)
                places << c;
        if (places.isEmpty()) {
            text->setExtraSelections(sel);
            found->setText(deep ? tr("not found in the %1 lines of this log").arg(QLocale().toString(doc->blockCount())) : tr("not found in this log"));
            return;
        }
        // (the place: the one at or after the cursor, or the next / the one before it)
        const int here = text->textCursor().selectionStart();
        int at = 0;
        while (at < places.size() - 1 && places[at].selectionStart() < here)
            at++;
        if (step && places[at].selectionStart() == here)
            at = int((at + step + places.size()) % places.size());
        else if (step < 0)
            at = int((at - 1 + places.size()) % places.size());
        for (int k = 0; k < places.size(); k++) {
            QTextEdit::ExtraSelection m;
            m.cursor = places[k];
            m.format.setBackground(k == at ? l.accent : l.picked);
            m.format.setForeground(k == at ? QColor(Qt::white) : l.text);
            sel << m;
        }
        text->setExtraSelections(sel);
        QTextCursor c = places[at];
        c.setPosition(c.selectionStart());
        text->setTextCursor(c);
        text->centerCursor();
        found->setText(deep ? tr("%1 of %2 in %3 lines").arg(at + 1).arg(places.size()).arg(QLocale().toString(doc->blockCount())) : tr("%1 of %2").arg(at + 1).arg(places.size()));
    }

    // to the line the note at the top spoke of
    void jumpInLog()
    {
        if (jump.isEmpty())
            return;
        const QTextCursor c = text->document()->find(jump.left(120), text->document()->characterCount() - 1, QTextDocument::FindBackward);
        if (!c.isNull()) {
            follow->setChecked(false);
            QTextCursor at = c;
            at.setPosition(c.selectionStart());
            text->setTextCursor(at);
            text->centerCursor();
            QTextEdit::ExtraSelection m;
            m.cursor = c;
            m.cursor.select(QTextCursor::LineUnderCursor);
            m.format.setBackground(shell::look().noteBack);
            text->setExtraSelections({m});
            jump.clear();
        }
    }

    // The note over the log: the last line of the start's log and of Klipper's that says something
    // went wrong (each with "Show"), or a quiet line that there is none
    void readWrong()
    {
        const QByteArray i = printer.toUtf8();
        const QString asked = printer;
        async(this, [i] { return QJsonObject{{"launch", take(nvm_log_json(i.constData(), "launch", 400))["text"]}, {"klippy", take(nvm_log_json(i.constData(), "klippy", 400))["text"]}}; },
              [this, asked](const QJsonObject &r) {
            if (asked != printer)
                return;
            bool any = false;
            for (int k = 0; k < 2; k++) {
                const QStringList lines = r[k ? "klippy" : "launch"].toString().split('\n');
                QString last;
                for (qsizetype n = lines.size() - 1; n >= 0 && last.isEmpty(); n--) {
                    // (Klipper's log repeats its configuration: a setting's name is not an error)
                    const bool setting = k && QRegularExpression(QStringLiteral("^[a-z_0-9]+ ?[=:]")).match(lines[n]).hasMatch();
                    if (!setting && problem(lines[n]))
                        last = lines[n].trimmed();
                }
                wrongText[k] = last;
                wrongLine[k]->setText(last.isEmpty() ? QString() : (k ? tr("Klipper's last error: %1") : tr("Last start: %1")).arg(last));
                wrongLine[k]->setVisible(!last.isEmpty());
                wrongShow[k]->setVisible(!last.isEmpty());
                any = any || !last.isEmpty();
            }
            // a chip crashed in this run: said under Klipper's error, as its cause
            const QJsonObject crash = status["running"].toBool() ? status.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
            if (!crash.isEmpty() && crash["over"].isNull()) {
                const QString chip = crash["klipper_name"].toString(crash["chip"].toString()), words = crash["words"].toString();
                const bool loop = crash["kind"].toString() == "loop", after = !wrongText[1].isEmpty();
                crashLine->setText(loop ? (after ? tr("… because chip \"%1\" keeps resetting: %2") : tr("Chip \"%1\" keeps resetting: %2")).arg(chip, words)
                                        : (after ? tr("… because chip \"%1\" crashed at %2: it locked up, %3") : tr("Chip \"%1\" crashed at %2: it locked up, %3")).arg(chip, shell::crashTime(crash), words));
                crashShow->setVisible(!crash["report"].toString().isEmpty() && onReport);
                crashRow->show();
                any = true;
            } else {
                crashRow->hide();
            }
            wrong->setVisible(any);
            fine->setText(tr("No errors in the start log or Klipper's log."));
            fine->setVisible(!any);
        });
    }

    void readLog()
    {
        const QString w0 = which->currentData().toString();
        if (w0.isEmpty() || printer.isEmpty() || busy)
            return;
        busy = true;
        hint->setText(w0 == "klippy" ? tr("Read from the printer's storage: while it is running, the last lines may be missing.") : QString());
        const QByteArray i = printer.toUtf8(), w = w0.toUtf8();
        // (the last 400 lines to read along; while something is looked for, as much as the library gives)
        const bool all = !find->text().isEmpty();
        const QString asked = printer + "/" + w0;
        async(this, [i, w, all] { return take(nvm_log_json(i.constData(), w.constData(), all ? ALL_LINES : 400)); }, [this, asked, all](const QJsonObject &r) {
            busy = false;
            if (asked != printer + "/" + which->currentData().toString() || all != !find->text().isEmpty())
                return readLog();
            deep = all;
            const QString t = r["text"].toString();
            // Klipper's log while a chip of this run crashed: scribbler's lines under Klipper's words for it (the core
            // says which: nvm_crash_json "annotate"), drawn here only - the log itself is not changed
            const QJsonObject crash = status["running"].toBool() ? status.value(QLatin1String("chip_crash")).toObject() : QJsonObject();
            const bool annotate = which->currentData().toString() == "klippy" && !crash.isEmpty() && crash["over"].isNull();
            const QString key = annotate ? crash["chip"].toString() + QString::number(crash["since"].toDouble()) : QString();
            if (t == raw && key == annotated)
                return jumpInLog();
            if (!annotate)
                return show(t, QJsonArray(), key);
            QJsonArray lines;
            for (const QString &line : t.split('\n'))
                lines.append(line);
            const QByteArray i = printer.toUtf8(), j = QJsonDocument(QJsonObject{{"op", "annotate"}, {"lines", lines}}).toJson(QJsonDocument::Compact);
            busy = true;
            async(this, [i, j] { return take(nvm_crash_json(i.constData(), j.constData())); }, [this, t, key, asked](const QJsonObject &a) {
                busy = false;
                if (asked != printer + "/" + which->currentData().toString())
                    return readLog();
                show(t, a["ok"].toBool() ? a["notes"].toArray() : QJsonArray(), key);
            });
        });
    }

    // the log's text in the view, with scribbler's line under each one the core annotated (notes: one per line)
    void show(const QString &t, const QJsonArray &notes, const QString &key)
    {
        raw = t;
        annotated = key;
        QString shown = t;
        QList<int> blocks;      // (the blocks that are annotations)
        if (!notes.isEmpty()) {
            const QStringList lines = t.split('\n');
            QStringList out;
            for (qsizetype n = 0; n < lines.size(); n++) {
                out << lines[n];
                const QJsonObject note = n < notes.size() ? notes[n].toObject() : QJsonObject();
                if (note.isEmpty())
                    continue;
                blocks << int(out.size());
                out << QStringLiteral("    ▍ scribbler: %1").arg(shell::crashLocal(note, note["first"].toBool(true) ? note["text"].toString() : note["again"].toString(note["text"].toString())));
            }
            shown = out.join('\n');
        }
        QScrollBar *sb = text->verticalScrollBar();
        const bool atEnd = sb->value() >= sb->maximum() - 4;
        const int at = sb->value();
        text->setPlainText(shown);
        for (int b : std::as_const(blocks))
            text->document()->findBlockByNumber(b).setUserState(ANNOTATION);
        if (!blocks.isEmpty())
            marks->rehighlight();
        sb->setValue(atEnd || follow->isChecked() ? sb->maximum() : at);
        if (!find->text().isEmpty())
            findInLog(0);
        jumpInLog();
    }

    QString printer, firstLog;
    bool listed = false;            // the logs of `printer` were listed (load)
    QJsonObject status;
    QFrame *wrong;                  // the note over the log: what went wrong
    QWidget *crashRow;              // ... and a chip that crashed, as its cause
    shell::OneLine *crashLine, *hint;
    QPushButton *crashShow;
    shell::OneLine *wrongLine[2] = {};      // ... at its last start, and in Klipper
    QPushButton *wrongShow[2] = {};
    QString wrongText[2], jump;     // the lines themselves; the one to go to once its log is read
    QLabel *fine, *found;
    QComboBox *which;
    QLineEdit *find;
    QCheckBox *follow;
    QPlainTextEdit *text;
    QSyntaxHighlighter *marks;
    QString raw, annotated, crashSeen;      // the log's own text as shown, and the crash its annotations are of
    bool deep = false;              // the log shown was read whole, for the find field
    bool busy = false;
};
