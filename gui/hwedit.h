// The Hardware page of a printer on its own hardware file (hardware.h hosts it): what the approved
// mock-up shows. A strip (the template and its changes, the config check, the changes that wait for a
// restart), notes (a hand edit, the hardware update offered), a toolbar (Add, Remove, Replace, Undo, History,
// how the chips run, Config lines, more), the tree of boards, connectors and parts beside the chosen
// thing's detail, and below them the tabs Parts, Connectors and pins, Buses, Config check.
// Everything changes the hardware file only (nvm_hw_do_json, through the page's run); printer.cfg is
// never written - Config lines gives the lines for the user to put in.
#pragma once
#include "hwsheets.h"
#include "hwdraft.h"
#include "holdertable.h"
#include "filament.h"

namespace hwk {

// what the page does for the editor: a command on the file (with the value being set, for a refusal under
// its field), how the chips run, a chip's detail, and so on
struct Hooks {
    std::function<void(const QJsonObject &, std::function<void(const QJsonObject &)>, const QString &, const QString &)> run;
    std::function<void(const QString &, const QString &)> setRun;       // (chip or "all", kind)
    std::function<void(QVBoxLayout *, const QString &, const QString &)> chipDetail;    // (board, chip)
    std::function<void()> explain, restart, changed, refetch;
    std::function<void(const QString &, bool)> said;      // (also the page's own line)
    std::function<void(const QString &)> pending;           // a sheet changed the file (the part, if one): counted while it runs
};

// a tab of the lower card: a word, underlined while chosen
class LowerTab : public QPushButton
{
public:
    explicit LowerTab(const QString &t) : QPushButton(t)
    {
        setCheckable(true);
        setAutoExclusive(true);
        setCursor(Qt::PointingHandCursor);
        const shell::Look l = shell::look();
        setStyleSheet(QStringLiteral("QPushButton { border: 0; border-bottom: 2px solid transparent; border-radius: 0; padding: 8px 12px; background: transparent; color: %1; }"
                                     "QPushButton:checked { border-bottom-color: %2; color: %3; }"
                                     "QPushButton:hover { color: %3; }")
                          .arg(l.soft.name(), l.mark.name(), l.text.name()));
    }
};

class Editor : public QWidget
{
public:
    Hooks hooks;

    Editor()
    {
        const shell::Look l = shell::look();
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(8);
        strip = new QHBoxLayout;
        strip->setSpacing(10);
        v->addLayout(strip);
        notes = new QVBoxLayout;
        notes->setSpacing(6);
        v->addLayout(notes);
        tools = new QHBoxLayout;
        tools->setSpacing(8);
        v->addLayout(tools);
        saidLine = new shell::OneLine;
        saidLine->setFixed(true);
        v->addWidget(saidLine);
        split = new QSplitter(Qt::Vertical);
        split->setChildrenCollapsible(false);
        hwSplitterLook(split);
        // the tree and the detail
        auto *upper = new QWidget;
        auto *uh = new QHBoxLayout(upper);
        uh->setContentsMargins(0, 0, 0, 0);
        uh->setSpacing(12);
        auto *treeCard = new QFrame;
        treeCard->setObjectName(QStringLiteral("shellCard"));
        treeCard->setMinimumWidth(300);
        auto *tl = new QVBoxLayout(treeCard);
        tl->setContentsMargins(8, 8, 6, 6);
        tl->setSpacing(6);
        auto *th = new QHBoxLayout;
        th->setSpacing(6);
        find = new QLineEdit;
        find->setObjectName(QStringLiteral("hwFilter"));
        find->setPlaceholderText(tr("Filter parts…"));
        find->setClearButtonEnabled(true);
        connect(find, &QLineEdit::textChanged, this, [this](const QString &t) {
            filter = t;
            buildTree();
        });
        th->addWidget(find, 1);
        boardsView = button(tr("Boards"), "pick", "hw");
        useView = button(tr("By use"), "pick", "hw");
        for (QPushButton *b : {boardsView, useView}) {
            b->setCheckable(true);
            th->addWidget(b);
        }
        boardsView->setChecked(true);
        connect(boardsView, &QPushButton::clicked, this, [this] { setByUse(false); });
        connect(useView, &QPushButton::clicked, this, [this] { setByUse(true); });
        tl->addLayout(th);
        tl->addWidget(rule());
        treeArea = scroller();
        auto *rowsBox = new QWidget;
        rows = new QVBoxLayout(rowsBox);
        rows->setContentsMargins(0, 0, 4, 0);
        rows->setSpacing(0);
        treeArea->setWidget(rowsBox);
        tl->addWidget(treeArea, 1);
        uh->addWidget(treeCard, 5);
        auto *detailCard = new QFrame;
        detailCard->setObjectName(QStringLiteral("shellCard"));
        auto *dl = new QVBoxLayout(detailCard);
        dl->setContentsMargins(4, 4, 4, 4);
        detailArea = scroller();
        dl->addWidget(detailArea);
        uh->addWidget(detailCard, 7);
        split->addWidget(upper);
        // the lower tabs
        auto *lower = new QFrame;
        lower->setObjectName(QStringLiteral("shellCard"));
        auto *lv = new QVBoxLayout(lower);
        lv->setContentsMargins(8, 2, 8, 8);
        lv->setSpacing(0);
        auto *tabs = new QHBoxLayout;
        tabs->setSpacing(4);
        const QList<QPair<QString, QString>> names{{"parts", tr("Parts")}, {"pins", tr("Connectors and pins")}, {"buses", tr("Buses")}, {"check", tr("Config check")}};
        for (const auto &n : names) {
            auto *t = new LowerTab(n.second);
            t->setObjectName(QStringLiteral("hwLower:") + n.first);
            connect(t, &QPushButton::clicked, this, [this, key = n.first] { showLower(key); });
            tabs->addWidget(t);
            lowerTabs.insert(n.first, t);
        }
        tabs->addStretch(1);
        lv->addLayout(tabs);
        lv->addWidget(rule());
        lowerArea = scroller();
        lv->addWidget(lowerArea, 1);
        split->addWidget(lower);
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 2);
        v->addWidget(split, 1);
        lowerTabs["parts"]->setChecked(true);
        treeArea->setMinimumHeight(6 * 28);
        detailArea->setMinimumHeight(6 * 28);
        lowerArea->setMinimumHeight(4 * 28);
        connect(split, &QSplitter::splitterMoved, this, [this] { QSettings().setValue(QStringLiteral("hardware/editable/lower"), split->sizes().value(1)); });
        (void)l;
    }

    // another printer: what was chosen goes
    void reset(const QString &printer)
    {
        id = printer;
        picked.clear();
        filter.clear();
        find->clear();
        folded.clear();
        opened.clear();
        hidden.clear();
        refusedField.clear();
        lastSaid.clear();
        lastBad = false;
        v = View();
    }

    // the file as read: everything shown again (the chosen row, the filter and the tab stay)
    void show(const QJsonObject &data, const QJsonObject &tweaks, int pending, const QSet<QString> &pendingParts)
    {
        v.data = data;
        v.tweaks = tweaks;
        waiting = pending;
        waitParts = pendingParts;
        buildStrip();
        buildNotes();
        sayDefault();
        buildTree();
        buildTools();
        buildDetail();
        buildLower();
        if (!sized) {
            sized = true;
            const int want = QSettings().value(QStringLiteral("hardware/editable/lower"), 0).toInt();
            QTimer::singleShot(0, this, [this, want] {
                const int all = split->height();
                const int low = want > 0 ? qMin(want, all - 200) : all * 38 / 100;
                split->setSizes({all - low, low});
            });
        }
    }

    // a row chosen: "part:ID", "board:ID", "chip:BOARD.CHIP", "mech"
    void select(const QString &key)
    {
        if (key != picked)
            refusedField.clear();
        picked = key;
        for (TreeRow *r : std::as_const(rowList))
            r->setChecked(r->key == key);
        buildTools();
        for (TreeRow *r : std::as_const(rowList))
            if (r->key == key)
                QTimer::singleShot(0, treeArea, [this, r] { treeArea->ensureWidgetVisible(r, 0, 40); });
        buildDetail();
        if (lowerKey == "pins")
            buildLower();
    }

    // what the last command said (amber: a refusal)
    void say(const QString &text, bool bad = false)
    {
        lastSaid = plain(text.section('\n', 0, 0).trimmed());
        lastBad = bad;
        if (!lastSaid.isEmpty())
            lastSaid = lastSaid.left(1).toUpper() + lastSaid.mid(1);
        sayDefault();
        saidLine->setToolTip(text);
    }

    // a value of the part shown that the core refused: said under its field, which keeps what was typed
    void refused(const QString &field, const QString &typed, const QString &why)
    {
        refusedField = field;
        refusedTyped = typed;
        refusedWhy = why;
        buildDetail();
    }

    // a value being typed in the detail (a look by the clock leaves it alone)
    bool editing() const
    {
        QWidget *f = QApplication::focusWidget();
        return f && detailArea->isAncestorOf(f) && (qobject_cast<QLineEdit *>(f) || qobject_cast<QAbstractSpinBox *>(f));
    }

    // For pictures and tests (the page's play word "hw"): true where the word is the editor's
    bool play(const QString &what, const QString &arg)
    {
        if (what == "select") {
            select(arg);
        } else if (what == "lower") {
            showLower(arg);
        } else if (what == "filter") {
            find->setText(arg);
        } else if (what == "view") {
            setByUse(arg == "use");
        } else if (what == "fold") {
            folded.contains(arg) ? (void)folded.remove(arg) : (void)folded.insert(arg);
            buildTree();
        } else if (what == "freepins") {    // the Connectors and pins tab's groups of free pins, all opened or closed
            if (auto *t = findChild<QTreeWidget *>(QStringLiteral("hwPinsTable")))
                for (int i = 0; i < t->topLevelItemCount(); i++)
                    if (t->topLevelItem(i)->childCount())
                        t->topLevelItem(i)->setExpanded(arg != "close");
        } else if (what == "pinsend") {     // that tab scrolled to its end, where the free pins are
            if (auto *t = findChild<QTreeWidget *>(QStringLiteral("hwPinsTable"))) {
                t->scrollToBottom();
                for (QWidget *w = t->parentWidget(); w; w = w->parentWidget())
                    if (auto *a = qobject_cast<QAbstractScrollArea *>(w))
                        a->verticalScrollBar()->setValue(a->verticalScrollBar()->maximum());
            }
        } else if (what == "open") {        // a "▸ Notes" or "▸ Acknowledged" of the check opened, a finding chosen ("sel:KEY")
            opened.contains(arg) ? (void)opened.remove(arg) : (void)opened.insert(arg);
            buildLower();
        } else if (what == "add") {
            QTimer::singleShot(0, this, [this, arg] { addSheet(arg); });
        } else if (what == "move") {
            QTimer::singleShot(0, this, [this, arg] { moveSheet(arg.isEmpty() ? pickedPart() : arg); });
        } else if (what == "replace") {
            QTimer::singleShot(0, this, [this, arg] { replaceSheet(arg.isEmpty() ? pickedPart() : arg); });
        } else if (what == "swap") {
            QTimer::singleShot(0, this, [this, arg] { swapSheet(arg); });
        } else if (what == "restart") {      // the strip's "Restart now"
            if (hooks.restart)
                hooks.restart();
        } else if (what == "undo") {         // the toolbar's Undo
            runOp(QJsonObject{{"op", "undo"}});
        } else if (what == "lines") {
            QTimer::singleShot(0, this, [this, arg] { linesSheet(arg == "all" ? QString() : arg); });
        } else if (what == "rename") {
            QTimer::singleShot(0, this, [this, arg] { renameSheet(arg.isEmpty() ? pickedPart() : arg); });
        } else if (what == "remove") {
            QTimer::singleShot(0, this, [this, arg] { removePart(arg.isEmpty() ? pickedPart() : arg); });
        } else if (what == "disable") {
            QTimer::singleShot(0, this, [this, arg] { disable(arg); });
        } else if (what == "removekit") {
            QTimer::singleShot(0, this, [this, arg] { removeKit(arg); });
        } else if (what == "changes") {
            QTimer::singleShot(0, this, [this] { changesSheet(this, v, [this] { backToTemplate(); }); });
        } else if (what == "correction") {
            QTimer::singleShot(0, this, [this, arg] { correction(arg.toInt()); });
        } else if (what == "handdiff") {
            QTimer::singleShot(0, this, [this] { handDiff(); });
        } else if (what == "fixall") {
            QTimer::singleShot(0, this, [this] { fixAll(); });
        } else if (what == "review") {      // the draft's review; "strict": the problems of a file from before the strict check
            QTimer::singleShot(0, this, [this] { review(); });
        } else if (what == "strict") {
            QTimer::singleShot(0, this, [this] { strictProblems(); });
        } else if (what == "showfile") {
            QTimer::singleShot(0, this, [this] { showFile(); });
        } else if (what == "menu") {        // "menu history|run|more": the toolbar's menu opened (closed by a click or Escape)
            if (QToolButton *b = findChild<QToolButton *>(QStringLiteral("hwMenu:") + arg))
                QTimer::singleShot(0, b, [b] { b->showMenu(); });
        } else if (what == "closemenu") {
            if (QWidget *m = QApplication::activePopupWidget())
                m->close();
        } else if (what == "sheet") {       // "sheet WORD ARG": the sheet in front (hwdialogs.h Sheet::play)
            if (auto *s = dynamic_cast<Sheet *>(QApplication::activeModalWidget()))
                s->play(arg.section(' ', 0, 0), arg.section(' ', 1));
        } else if (what == "shot") {        // "shot FILE.png": the window as on the screen, the sheet or menu in front included
            // (painted first: a change made just before is on the screen, not only in the widgets)
            for (QWidget *w : QApplication::topLevelWidgets())
                if (w->isVisible())
                    w->repaint();
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
            if (QScreen *s = QGuiApplication::primaryScreen()) {
                QRect r = window()->frameGeometry();
                for (QWidget *w : QApplication::topLevelWidgets())
                    if (w->isVisible() && w != window() && (w->isModal() || w->inherits("QMenu")))
                        r = r.united(w->frameGeometry());
                s->grabWindow(0, r.x(), r.y(), r.width(), r.height()).save(arg);
            }
        } else {
            return false;
        }
        return true;
    }

private:
    QString id, picked, filter, lowerKey = QStringLiteral("parts");
    View v;
    bool byUse = false, sized = false;
    int waiting = 0;
    QSet<QString> waitParts, folded, opened, hidden, openFree;
    QString refusedField, refusedTyped, refusedWhy, lastSaid;
    bool lastBad = false;
    QHBoxLayout *strip, *tools;
    QVBoxLayout *notes, *rows;
    shell::OneLine *saidLine;
    QSplitter *split;
    QLineEdit *find;
    QPushButton *boardsView, *useView;
    QScrollArea *treeArea, *detailArea, *lowerArea;
    QHash<QString, LowerTab *> lowerTabs;
    QList<TreeRow *> rowList;

    static QScrollArea *scroller()
    {
        auto *a = new QScrollArea;
        a->setWidgetResizable(true);
        a->setFrameShape(QFrame::NoFrame);
        a->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        a->viewport()->setAutoFillBackground(false);
        const shell::Look l = shell::look();
        a->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }"
                                        "QScrollBar:vertical { background: transparent; width: 8px; margin: 0; border: 0; }"
                                        "QScrollBar::handle:vertical { background: %1; border-radius: 4px; min-height: 28px; }"
                                        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
                                        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }")
                             .arg(shell::blend(l.card, l.text, 0.22).name()));
        return a;
    }
    static void clear(QLayout *l) { Sheet::clearLayout(l); }

    QString pickedPart() const { return picked.startsWith(QStringLiteral("part:")) ? picked.mid(5) : QString(); }
    QString modelWord() const
    {
        const QString t = v.file()["template"].toString().section('/', -1);
        return t.toUpper().replace('-', ' ');
    }
    void runOp(const QJsonObject &op, std::function<void(const QJsonObject &)> then = nullptr, const QString &field = QString(), const QString &typed = QString())
    {
        if (hooks.run)
            hooks.run(op, then, field, typed);
    }
    // after a sheet changed the file: what it said, read again
    // the core's line in the page's words: "parts.hotend_temp" and a leading "hotend_temp:" become the part's name
    QString plain(QString t) const
    {
        static const QRegularExpression path(QStringLiteral("\\bparts\\.([a-z0-9_]+)\\b")), lead(QStringLiteral("^([a-z0-9_]+):"));
        for (auto m = path.globalMatch(t); m.hasNext();) {
            const auto x = m.next();
            if (!v.part(x.captured(1)).isEmpty())
                t.replace(x.captured(0), v.partName(x.captured(1)));
        }
        const auto m = lead.match(t);
        if (m.hasMatch() && !v.part(m.captured(1)).isEmpty())
            t.replace(0, m.capturedLength(1), v.partName(m.captured(1)));
        return t;
    }

    void done(const QJsonObject &r, const QString &show = QString())
    {
        if (hooks.pending)
            hooks.pending(show.startsWith(QStringLiteral("part:")) ? show.section(':', 1) : QString());
        if (!show.isEmpty())
            picked = show;
        say(saidOf(r));
        if (hooks.said)
            hooks.said(saidOf(r), false);
        if (hooks.refetch)
            hooks.refetch();
        if (hooks.changed)
            hooks.changed();
    }

    // ---- the strip

    struct Counts {
        int problems = 0, unused = 0, notes = 0, acked = 0;
    };
    Counts counts() const
    {
        Counts c;
        for (const auto &x : v.findings()) {
            const QJsonObject f = x.toObject();
            if (f["acknowledged"].toBool())
                c.acked++;
            else if (f["class"].toString() == "note")
                c.notes++;
            else if (f["class"].toString() == "unused")
                c.unused++;
            else
                c.problems++;
        }
        return c;
    }
    bool checked() const
    {
        const QJsonObject c = v.file()["config_check"].toObject();
        return !c.isEmpty() && c["no_config"].isNull() && c["error"].toString().isEmpty();
    }

    void buildStrip()
    {
        const shell::Look l = shell::look();
        clear(strip);
        const QJsonObject f = v.file(), check = f["config_check"].toObject();
        // the template and its changes
        auto *tpl = new QFrame;
        tpl->setObjectName(QStringLiteral("shellCard"));
        auto *tl = new QHBoxLayout(tpl);
        tl->setContentsMargins(12, 7, 12, 7);
        const int n = int(v.changes().size());
        auto *tt = rich(tr("<b>%1</b> template <span style=\"color: %2;\">rev %3</span> · <a href=\"changes\" style=\"color: %4; text-decoration: none;\">%5</a>")
                            .arg(modelWord().toHtmlEscaped(), l.softer.name()).arg(f["template_rev"].toInt()).arg(l.link.name(),
                                 n == 0 ? tr("no changes") : n == 1 ? tr("1 change") : tr("%1 changes").arg(n)), l.text);
        // (a printer of the user's own has no template: its file was drafted from its printer.cfg)
        if (f["template"].toString().isEmpty())
            tt->setText(f["draft"].isObject() ? tr("<b>Your own printer</b> <span style=\"color: %1;\">· hardware drafted from %2</span>")
                                                    .arg(l.softer.name(), f["draft"].toObject()["from"].toString(QStringLiteral("printer.cfg")).toHtmlEscaped())
                                              : tr("<b>Your own printer</b> <span style=\"color: %1;\">· its own hardware file</span>").arg(l.softer.name()));
        tt->setObjectName(QStringLiteral("hwTemplateLine"));
        tt->setWordWrap(false);
        connect(tt, &QLabel::linkActivated, this, [this] { changesSheet(this, v, [this] { backToTemplate(); }); });
        tl->addWidget(tt);
        strip->addWidget(tpl);
        // the config check
        auto *cc = new QFrame;
        auto *cl = new QHBoxLayout(cc);
        cl->setContentsMargins(12, 5, 8, 5);
        const Counts c = counts();
        const bool strict = check["strict"].toBool();
        if (!checked()) {
            cc->setObjectName(QStringLiteral("shellCard"));
            cl->addWidget(words(tr("Not checked against printer.cfg yet: %1.").arg(check["no_config"].toString(check["error"].toString(tr("the printer hasn't been started since it was made")))), l.soft), 1);
        } else if (c.problems == 0 && c.unused == 0) {
            cc->setObjectName(QStringLiteral("hwOk"));
            QString t = c.notes ? tr("Agrees with printer.cfg (%1).").arg(c.notes == 1 ? tr("1 note") : tr("%1 notes").arg(c.notes)) : tr("Agrees with printer.cfg.");
            t += QStringLiteral(" ") + tr("Checked %1; scribbler never writes that file.").arg(check["source"].toString());
            if (strict)
                t += QStringLiteral(" · ") + tr("Strict: a start is refused on a problem.");
            auto *w = words(t, l.okText);
            w->setObjectName(QStringLiteral("hwCheckLine"));
            cl->addWidget(w, 1);
        } else {
            cc->setObjectName(QStringLiteral("shellCard"));
            QString t = tr("Config check: ");
            t += c.problems ? QStringLiteral("<b style=\"color: %1;\">%2</b>").arg(l.badText.name(), c.problems == 1 ? tr("1 problem") : tr("%1 problems").arg(c.problems)) : tr("no problems");
            if (c.unused)
                t += tr(", %1 unused").arg(c.unused);
            t += QStringLiteral("<span style=\"color: %1;\"> · %2</span>").arg(l.softer.name(), tr("against printer.cfg, %1").arg(check["source"].toString()).toHtmlEscaped());
            if (strict)
                t += QStringLiteral(" · <span style=\"color: %1;\">%2</span>").arg(l.waitText.name(), tr("strict: the next start is refused"));
            auto *w = rich(t, l.text);
            w->setObjectName(QStringLiteral("hwCheckLine"));
            cl->addWidget(w, 1);
            auto *review = button(tr("Review…"), "small");
            connect(review, &QPushButton::clicked, this, [this] { showLower(QStringLiteral("check")); });
            cl->addWidget(review);
        }
        strip->addWidget(cc, 1);
        // what waits for a restart
        if (waiting > 0 && v.running()) {
            auto *pend = new QFrame;
            pend->setObjectName(QStringLiteral("shellNote"));
            auto *pl = new QHBoxLayout(pend);
            pl->setContentsMargins(12, 5, 8, 5);
            pl->setSpacing(8);
            auto *dot = new QLabel;
            dot->setFixedSize(8, 8);
            dot->setStyleSheet(QStringLiteral("background: %1; border-radius: 4px;").arg(l.dotWait.name()));
            pl->addWidget(dot);
            auto *w = words(waiting == 1 ? tr("1 change waits for a restart") : tr("%1 changes wait for a restart").arg(waiting), l.noteText);
            w->setWordWrap(false);
            w->setObjectName(QStringLiteral("hwPending"));
            pl->addWidget(w);
            auto *now = button(tr("Restart now"), "small");
            connect(now, &QPushButton::clicked, this, [this] {
                if (hooks.restart)
                    hooks.restart();
            });
            pl->addWidget(now);
            strip->addWidget(pend);
        }
    }

    // ---- notes: the file unreadable, edited by hand, the hardware update offered

    QFrame *note(const QString &html, bool bad = false)
    {
        const shell::Look l = shell::look();
        auto *n = new QFrame;
        n->setObjectName(bad ? QStringLiteral("shellBad") : QStringLiteral("shellNote"));
        auto *h = new QHBoxLayout(n);
        h->setContentsMargins(12, 8, 10, 8);
        h->setSpacing(8);
        auto *t = rich(html, bad ? l.badText : l.noteText);
        h->addWidget(t, 1);
        return n;
    }
    QPushButton *noteButton(QFrame *n, const QString &text)
    {
        auto *b = button(text, "small");
        static_cast<QHBoxLayout *>(n->layout())->addWidget(b, 0, Qt::AlignVCenter);
        return b;
    }

    void buildNotes()
    {
        clear(notes);
        const QJsonObject f = v.file();
        if (!f["error"].toString().isEmpty()) {
            notes->addWidget(note(tr("<b>The hardware file doesn't read</b>, so the printer won't start from it: %1").arg(f["error"].toString().toHtmlEscaped()), true));
        }
        if (!f["edited_by_hand"].toString().isEmpty() && !hidden.contains(QStringLiteral("hand"))) {
            auto *n = note(tr("<b>hardware.json was changed outside scribbler</b> since its last save. It still reads, so the printer uses it as it is now."));
            n->setObjectName(QStringLiteral("shellNote"));
            connect(noteButton(n, tr("What changed")), &QPushButton::clicked, this, [this] { handDiff(); });
            connect(noteButton(n, tr("Undo it")), &QPushButton::clicked, this, [this] { runOp(QJsonObject{{"op", "undo"}}); });
            notes->addWidget(n);
        }
        bridgeNote();
        // a draft made from printer.cfg and not reviewed yet: said, with its review
        if (f["draft"].isObject()) {
            auto *n = note(draftLine(f["draft"].toObject()) + QStringLiteral(" ")
                           + tr("scribbler worked out this hardware from the printer's configuration. The printer runs as it is; the review lists what scribbler was not sure of."));
            n->setObjectName(QStringLiteral("shellNote"));
            auto *b = noteButton(n, f["draft"].toObject()["items"].toInt() ? tr("Review…") : tr("Finish…"));
            b->setObjectName(QStringLiteral("hwReview"));
            connect(b, &QPushButton::clicked, this, [this] { review(); });
            notes->addWidget(n);
        }
        // a file from before the strict check with what that check finds: said, and the printer still starts
        const QJsonArray strict = f["strict_findings"].toArray();
        if (!strict.isEmpty() && f["error"].toString().isEmpty()) {
            auto *n = note(tr("<b>%1 in the hardware file</b> (the printer still starts). This file was written before scribbler checked for them.").arg(problemsWord(int(strict.size()))));
            n->setObjectName(QStringLiteral("shellNote"));
            auto *b = noteButton(n, tr("Show…"));
            b->setObjectName(QStringLiteral("hwStrict"));
            connect(b, &QPushButton::clicked, this, [this] { strictProblems(); });
            notes->addWidget(n);
        }
        // the hardware update (update.rs's plan), shown here even where the launcher's "Not now" hid it
        const QJsonObject upd = f["update"].toObject();
        if (upd["available"].toBool()) {
            QStringList lines;
            for (const auto &l : upd["plain"].toArray())
                lines << l.toString().toHtmlEscaped();
            auto *n = note(tr("<b>Hardware update available.</b> %1").arg(lines.join(QStringLiteral("<br>"))));
            connect(noteButton(n, tr("What changes")), &QPushButton::clicked, this, [this] { updateSheetHere(); });
            auto *go = noteButton(n, tr("Update"));
            go->setEnabled(!v.running());
            go->setToolTip(v.running() ? tr("Stop the printer to update its hardware") : QString());
            connect(go, &QPushButton::clicked, this, [this] { runOp(QJsonObject{{"op", "update"}, {"path", QString()}}); });
            notes->addWidget(n);
        }
        // the user's own values an update left: his stay, the template's when he asks
        const QJsonArray cs = f["corrections"].toArray();
        int shown = 0;
        for (int i = 0; i < cs.size(); i++) {
            const QJsonObject c = cs[i].toObject();
            if (hidden.contains(c["path"].toString()) || shown >= 3)
                continue;
            shown++;
            const QString html = tr("<b>Your %1 was kept</b> by the hardware update: %2, where the %3 template now says %4.")
                                     .arg(changeWords(v, c["path"].toString()).toHtmlEscaped(), valueText(c["yours"]).toHtmlEscaped(), modelWord().toHtmlEscaped(),
                                          valueText(c["template"]).toHtmlEscaped());
            auto *n = note(html);
            connect(noteButton(n, tr("Compare")), &QPushButton::clicked, this, [this, i] { correction(i); });
            connect(noteButton(n, tr("Use the template's")), &QPushButton::clicked, this, [this, path = c["path"].toString()] { runOp(QJsonObject{{"op", "update"}, {"path", path}}); });
            connect(noteButton(n, tr("Keep mine")), &QPushButton::clicked, this, [this, path = c["path"].toString()] {
                hidden.insert(path);
                buildNotes();
            });
            notes->addWidget(n);
        }
    }

    // the update's "What changes" from this page
    void updateSheetHere()
    {
        const UpdateChoice c = updateSheet(this, id, v.file()["update"].toObject(), v.running());
        if (c.answer == 1) {
            const QStringList paths = c.take;
            runOp(QJsonObject{{"op", "update"}, {"path", QString()}}, [this, paths](const QJsonObject &) {
                for (const QString &p : paths)
                    runOp(QJsonObject{{"op", "update"}, {"path", p}});
            });
        } else if (c.answer == 2) {
            runOp(QJsonObject{{"op", "update-not-now"}});
        }
    }

    // the draft's review (hwdraft.h); "Show" on an item brings that part to the front here
    void review()
    {
        ReviewSheet s(this, id, [this](const QString &pid) { return v.partName(pid); });
        s.onChanged = [this] {
            if (hooks.pending)
                hooks.pending(QString());
            if (hooks.refetch)
                hooks.refetch();
            if (hooks.changed)
                hooks.changed();
        };
        s.exec();
        if (!s.goTo.isEmpty())
            select(s.goTo);
    }

    void strictProblems()
    {
        if (strictSheet(this, v.file()["strict_findings"].toArray()))
            showFile();
    }

    // whether the file carries anything a review lists: a draft's block, or a mark on a part, a joint or a body
    bool reviewable() const
    {
        const QJsonObject f = v.file(), m = f["mechanics"].toObject();
        if (f["draft"].isObject())
            return true;
        for (const QJsonObject &p : v.parts())
            if (!p["marks"].toObject().isEmpty())
                return true;
        for (const char *under : {"joints", "bodies"}) {
            const QJsonObject o = m[QLatin1String(under)].toObject();
            for (auto it = o.begin(); it != o.end(); ++it)
                if (!it.value().toObject()["marks"].toObject().isEmpty())
                    return true;
        }
        return false;
    }

    void correction(int i)
    {
        const QJsonArray cs = v.file()["corrections"].toArray();
        if (i < 0 || i >= cs.size())
            return;
        const QJsonObject c = cs[i].toObject();
        if (correctionSheet(this, v, c))
            runOp(QJsonObject{{"op", "update"}, {"path", c["path"].toString()}});
    }

    void handDiff()
    {
        if (handEditSheet(this, v.file()["edited_by_hand"].toString()))
            runOp(QJsonObject{{"op", "undo"}});
    }

    // ---- the toolbar

    QToolButton *menuButton(const QString &text, const QString &name)
    {
        auto *b = new QToolButton;
        b->setObjectName(QStringLiteral("hwMenu:") + name);
        b->setProperty("shell", "plain");
        b->setText(text);
        b->setPopupMode(QToolButton::InstantPopup);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        b->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
        if (name != "more")
            b->setText(text + QStringLiteral("  ▾"));
        auto *m = new QMenu(b);
        m->setToolTipsVisible(true);
        b->setMenu(m);
        return b;
    }
    void gap()
    {
        auto *s = new QFrame;
        s->setFixedSize(1, 22);
        s->setStyleSheet(QStringLiteral("background: %1;").arg(shell::look().line.name()));
        tools->addSpacing(4);
        tools->addWidget(s);
        tools->addSpacing(4);
    }

    // how the chips run, as the menu's button says it
    QString runWord() const
    {
        int sim = 0, emu = 0;
        for (const QJsonObject &c : v.chips()) {
            sim += c["run"].toString() == "simulated";
            emu += c["run"].toString() == "emulated";
        }
        QString w = sim && !emu ? (v.chips().size() == 1 ? tr("Simulated") : tr("All simulated")) : emu && !sim ? (v.chips().size() == 1 ? tr("Emulated") : tr("All emulated")) : tr("Chosen per chip");
        if (onlySimulated())
            return w;           // (nothing to choose, so nothing unproven to warn of either: there is no other way to run them)
        for (const auto &x : v.tweaks["chips"].toArray())
            if (!x.toObject()["unproven"].toString().isEmpty() && x.toObject()["kind"].toString() == "simulated")
                return w + (x.toObject()["not_recommended"].toBool() ? tr(" · not recommended") : tr(" · unproven"));
        return w;
    }

    // every chip of this printer can only be simulated (a printer of the user's own on boards with no emulated model):
    // the page then says "Simulated" and offers nothing else
    bool onlySimulated() const
    {
        const QJsonArray list = v.tweaks["chips"].toArray();
        if (list.isEmpty())
            return false;
        for (const auto &x : list)
            if (!x.toObject()["simulated_only"].toBool())
                return false;
        return true;
    }

    void buildTools()
    {
        clear(tools);
        const bool readable = v.file()["error"].toString().isEmpty();
        auto *add = button(tr("+ Add…"), "main");
        add->setObjectName(QStringLiteral("hwAdd"));
        add->setEnabled(readable);
        connect(add, &QPushButton::clicked, this, [this] { addSheet(QString()); });
        tools->addWidget(add);
        const QString pid = pickedPart();
        auto *remove = button(tr("Remove"), "plain");
        remove->setEnabled(!pid.isEmpty());
        connect(remove, &QPushButton::clicked, this, [this] { removePart(pickedPart()); });
        tools->addWidget(remove);
        auto *replace = button(tr("Replace…"), "plain");
        replace->setEnabled(!pid.isEmpty() && !ReplaceSheet::candidates(v, v.part(pid)).isEmpty());
        connect(replace, &QPushButton::clicked, this, [this] { replaceSheet(pickedPart()); });
        tools->addWidget(replace);
        gap();
        auto *undo = button(tr("Undo"), "plain");
        undo->setToolTip(tr("Back to before the hardware file's last change (made here, by command or by hand)"));
        connect(undo, &QPushButton::clicked, this, [this] { runOp(QJsonObject{{"op", "undo"}}); });
        tools->addWidget(undo);
        auto *hist = menuButton(tr("History"), QStringLiteral("history"));
        connect(hist->menu(), &QMenu::aboutToShow, this, [this, hist] { fillHistory(hist->menu()); });
        tools->addWidget(hist);
        gap();
        if (!v.chips().isEmpty()) {
            auto *rl = words(v.chips().size() == 1 ? tr("Run the chip") : tr("Run the chips"), shell::look().soft);
            rl->setWordWrap(false);
            tools->addWidget(rl);
            if (onlySimulated()) {
                // (held at Simulated: said, with why, and no menu)
                auto *held = words(runWord(), shell::look().text);
                held->setObjectName(QStringLiteral("hwRunHeld"));
                held->setWordWrap(false);
                const QString reason = v.tweaks["chips"].toArray().first().toObject()["simulated_only_why"].toString();
                held->setToolTip(v.chips().size() == 1 ? tr("This chip can only be simulated: %1.").arg(reason) : tr("These chips can only be simulated: %1.").arg(reason));
                tools->addWidget(held);
                auto *why = words(tr("(cannot be emulated)"), shell::look().softer);
                why->setWordWrap(false);
                why->setToolTip(held->toolTip());
                tools->addWidget(why);
                gap();
            }
            auto *runB = menuButton(runWord(), QStringLiteral("run"));
            runB->setVisible(!onlySimulated());
            QMenu *m = runB->menu();
            const QString w = runWord().section(QStringLiteral(" · "), 0, 0);
            QAction *s = m->addAction(v.chips().size() == 1 ? tr("Simulated") : tr("All simulated"), this, [this] { runAll(QStringLiteral("simulated")); });
            QAction *e = m->addAction(v.chips().size() == 1 ? tr("Emulated") : tr("All emulated"), this, [this] { runAll(QStringLiteral("emulated")); });
            s->setCheckable(true);
            e->setCheckable(true);
            s->setChecked(w == s->text());
            e->setChecked(w == e->text());
            s->setToolTip(hwui::simulatedMeans());
            e->setToolTip(hwui::emulatedMeans());
            if (v.chips().size() > 1) {
                QAction *each = m->addAction(tr("Chosen per chip"), this, [this] {
                    const QJsonObject c = v.chips().first();
                    select(QStringLiteral("chip:%1.%2").arg(c["board"].toString(), c["name"].toString()));
                });
                each->setCheckable(true);
                each->setChecked(w == each->text());
                each->setToolTip(tr("Each chip has its own setting: choose the chip in the list"));
            }
            m->addSeparator();
            m->addAction(tr("Emulated or simulated: what's the difference?"), this, [this] {
                if (hooks.explain)
                    hooks.explain();
            });
            tools->addWidget(runB);
            gap();
        }
        auto *lines = button(tr("Config lines…"), "plain");
        lines->setToolTip(tr("The printer.cfg lines for this hardware, for you to put in: scribbler never writes printer.cfg"));
        connect(lines, &QPushButton::clicked, this, [this] { linesSheet(QString()); });
        tools->addWidget(lines);
        auto *more = menuButton(QStringLiteral("···"), QStringLiteral("more"));
        more->setAccessibleName(tr("More actions for the hardware"));
        QMenu *m = more->menu();
        m->addAction(tr("Check against printer.cfg now"), this, [this] { checkNow(); });
        m->addAction(tr("Show the hardware file"), this, [this] { showFile(); });
        QAction *rv = m->addAction(tr("Review guessed and inferred values…"), this, [this] { review(); });
        rv->setEnabled(reviewable());
        rv->setToolTip(reviewable() ? tr("Everything in the hardware file that is marked as guessed, inferred or taken from printer.cfg, to confirm one by one")
                                    : tr("Nothing in this hardware file is marked as guessed, inferred or taken from printer.cfg"));
        m->addSeparator();
        m->addAction(tr("Back to the template…"), this, [this] { backToTemplate(); })->setVisible(!v.file()["template"].toString().isEmpty());
        tools->addWidget(more);
        tools->addStretch(1);
    }

    // "All simulated": where a chip has no simulated model yet, asked first; where it is unproven on the model, said
    void runAll(const QString &kind)
    {
        if (kind == "simulated") {
            QString unproven;
            bool advised = false;       // (the model was taken off the list of those proven: emulated chips are recommended)
            for (const auto &x : v.tweaks["chips"].toArray())
                if (unproven.isEmpty()) {
                    unproven = x.toObject()["unproven"].toString();
                    advised = x.toObject()["not_recommended"].toBool();
                }
            if (!unproven.isEmpty()
                && !ask(this, advised ? tr("Simulated: not recommended on this model") : tr("Simulated: unproven on this model"), paras({unproven.toHtmlEscaped(), tr("You can switch back to emulated at any time.")}), tr("Simulate anyway")))
                return;
        }
        if (hooks.setRun)
            hooks.setRun(QStringLiteral("all"), kind);
    }

    // the History menu: the file's saves, newest first (the current one first), going back to one; the last hardware
    // update undone; what the updates took; back to the template
    void fillHistory(QMenu *m)
    {
        m->clear();
        const QByteArray i = id.toUtf8();
        const QJsonObject r = take(nvm_hw_do_json(i.constData(), "{\"op\":\"history\"}"));
        static const QRegularExpression save(QStringLiteral("^\\s+(\\d+)\\s+(\\S+) (\\S+) UTC\\s+(.*?)(\\s+<- the file now)?$"));
        QList<std::tuple<QString, QDateTime, QString, bool>> saves;
        QStringList taken;
        bool moves = false;
        for (const auto &x : r["lines"].toArray()) {
            const QString line = x.toString();
            if (line.startsWith(QStringLiteral("moves between")))
                moves = true;
            if ((line.contains(QStringLiteral("correction")) && line.contains(QStringLiteral("start"))) || line.contains(QStringLiteral("hardware update"))) {
                taken << line.trimmed();
                continue;
            }
            const auto mm = save.match(line);
            if (!mm.hasMatch() || moves)
                continue;
            QDateTime t = QDateTime::fromString(mm.captured(2) + ' ' + mm.captured(3), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            t.setTimeZone(QTimeZone::utc());
            QString what = mm.captured(4);
            if (what.startsWith(QStringLiteral("changed: "))) {
                what = historyWords(v, what.mid(9));
            } else if (what == "the first one kept") {
                what = tr("The first save kept");
            } else {
                what = what.left(1).toUpper() + what.mid(1);
            }
            saves << std::make_tuple(mm.captured(1), t.toLocalTime(), what, !mm.captured(5).isEmpty());
        }
        std::stable_sort(saves.begin(), saves.end(), [](const auto &a, const auto &b) { return std::get<0>(a).toLongLong() > std::get<0>(b).toLongLong(); });
        int n = 0;
        for (const auto &[stamp, when, what, now] : saves) {
            if (n++ >= 10)
                break;
            const QString at = QLocale().toString(when, QLocale::ShortFormat);
            QAction *a = m->addAction(now ? tr("%1   ·   now").arg(what) : tr("%1   ·   %2 · Revert to this…").arg(what, at));
            a->setToolTip(at);
            if (now) {
                a->setEnabled(false);
                continue;
            }
            const QString st = stamp, w = what, t = at;
            const int back = n - 1;
            connect(a, &QAction::triggered, this, [this, st, w, t, back] {
                if (ask(this, tr("Revert to an earlier save"),
                        paras({tr("Back to the hardware file as it was after \"<b>%1</b>\" (%2).").arg(w.toHtmlEscaped(), t),
                               back == 1 ? tr("The 1 change since then goes out; it stays in History.") : tr("The %1 changes since then go out; they stay in History.").arg(back)}),
                        tr("Revert")))
                    runOp(QJsonObject{{"op", "revert"}, {"to", st}});
            });
        }
        if (saves.isEmpty())
            m->addAction(tr("No saves yet"))->setEnabled(false);
        // the last hardware update, while the file is as it left it: undone whole (its lock too)
        const QJsonObject last = v.file()["last_update"].toObject();
        if (!last.isEmpty()) {
            m->addSeparator();
            QAction *u = m->addAction(tr("Undo the hardware update of %1").arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(qint64(last["at"].toDouble())), QLocale::ShortFormat)));
            u->setEnabled(!v.running());
            connect(u, &QAction::triggered, this, [this] { runOp(QJsonObject{{"op", "update-undo"}}); });
        }
        // what the hardware updates took (and, before 2026-12-11, the starts by themselves), each a line here
        if (!taken.isEmpty()) {
            m->addSeparator();
            for (const QString &t : std::as_const(taken)) {
                static const QRegularExpression stampAt(QStringLiteral("^(\\S+ \\S+)( UTC)?\\s+"));
                QString what = t;
                QString when;
                if (const auto s = stampAt.match(t); s.hasMatch()) {
                    QDateTime d = QDateTime::fromString(s.captured(1), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    d.setTimeZone(QTimeZone::utc());
                    when = d.isValid() ? QLocale().toString(d.toLocalTime(), QLocale::ShortFormat) : s.captured(1);
                    what = t.mid(s.capturedLength());
                }
                QAction *a = m->addAction(when.isEmpty() ? what.left(1).toUpper() + what.mid(1) : tr("%1   ·   %2").arg(what.left(1).toUpper() + what.mid(1), when));
                a->setEnabled(false);
                a->setObjectName(QStringLiteral("hwHistoryCorrection"));
            }
        }
        m->addSeparator();
        m->addAction(tr("Back to the template…"), this, [this] { backToTemplate(); })->setVisible(!v.file()["template"].toString().isEmpty());
    }

    void backToTemplate()
    {
        const int n = int(v.changes().size());
        if (ask(this, tr("Back to the template"),
                paras({tr("The hardware file goes back to the %1 template as it is now (rev %2). %3").arg(modelWord().toHtmlEscaped()).arg(v.file()["template_rev"].toInt())
                           .arg(n == 0 ? tr("It has no changes.") : n == 1 ? tr("The 1 change goes, added kits included.") : tr("All %1 changes go, added kits included.").arg(n)),
                       tr("They stay in History; Undo brings them back. Each chip keeps how it runs. printer.cfg is not touched.")}),
                tr("Back to the template")))
            runOp(QJsonObject{{"op", "revert"}, {"to", "template"}});
    }

    void checkNow()
    {
        say(tr("Reading printer.cfg…"));
        runOp(QJsonObject{{"op", "lint"}}, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                return;
            const Counts c = counts();
            say(c.problems + c.unused ? tr("Checked printer.cfg: %1 problems, %2 unused.").arg(c.problems).arg(c.unused) : tr("Checked printer.cfg: it agrees with the hardware."));
        });
    }

    void showFile()
    {
        const shell::Look l = shell::look();
        Sheet s(this, tr("The hardware file"), 600);
        s.body->addWidget(rich(tr("This printer's hardware is in %1 in its folder, with %2 and the saves in %3. You can edit it by hand: comments and layout are kept, and the next start checks it.")
                                   .arg(k(QStringLiteral("hardware.json")), k(QStringLiteral("hardware.lock.json")), k(QStringLiteral("hw-history"))), l.text));
        auto *open = s.addButton(tr("Open the folder"), "plain");
        const QString dir = QFileInfo(v.file()["file"].toString()).absolutePath();
        connect(open, &QPushButton::clicked, &s, [dir] { QDesktopServices::openUrl(QUrl::fromLocalFile(dir)); });
        auto *close = s.addButton(tr("Close"), "main");
        connect(close, &QPushButton::clicked, &s, &QDialog::accept);
        s.fit(620);
        s.exec();
    }

    void sayDefault()
    {
        const shell::Look l = shell::look();
        QString t = lastSaid;
        if (t.isEmpty())
            t = v.running() ? tr("Changes to parts take effect when the printer is restarted.") : tr("Changes take effect at the printer's next start.");
        saidLine->setColor(lastBad ? l.waitText : lastSaid.isEmpty() ? l.softer : l.soft);
        saidLine->setText(t);
    }

    // ---- the tree

    QList<Tag> tagsOf(const QJsonObject &p) const
    {
        QList<Tag> t;
        const QString pid = p["id"].toString();
        if (!p["kit"].toString().isEmpty())
            t << Tag{Tag::Kit, v.kitName(p["kit"].toString())};
        if (p["is"].toString() == QLatin1String("adapter/cortex-bridge"))
            t << Tag{Tag::Sim, tr("simulated")};
        if (v.added(pid))
            t << Tag{Tag::Added, tr("added")};
        else if (v.changed(pid))
            t << Tag{Tag::Changed, tr("changed")};
        if (!p["enabled"].toBool(true))
            t << Tag{Tag::Off, tr("disabled")};
        if (waitParts.contains(pid) && v.running())
            t << Tag{Tag::Wait, tr("after restart")};
        return t;
    }
    bool matches(const QJsonObject &p) const
    {
        const QString f = filter.trimmed().toLower();
        if (f.isEmpty())
            return true;
        return (v.partName(p) + ' ' + p["id"].toString() + ' ' + p["is"].toString() + ' ' + p["name"].toString() + ' ' + p["cfg"].toString() + ' '
                + (p["kit"].toString().isEmpty() ? QString() : v.kitName(p["kit"].toString())))
            .toLower()
            .contains(f);
    }
    TreeRow *row(const QString &key, const QString &conn, const QString &name, const QString &sub, const QList<Tag> &tags, int depth, bool head = false)
    {
        auto *r = new TreeRow;
        r->key = key;
        r->conn = conn;
        r->name = name;
        r->sub = sub;
        r->tags = tags;
        r->depth = depth;
        r->head = head;
        r->setObjectName(QStringLiteral("hwRow:") + key);
        QStringList acc{name};
        for (const Tag &t : tags)
            acc << t.text;
        r->setAccessibleName(acc.join(QStringLiteral(", ")));
        if (!key.isEmpty())
            connect(r, &QAbstractButton::clicked, this, [this, key] { select(key); });
        else
            r->quiet = true;
        rows->addWidget(r);
        rowList << r;
        return r;
    }
    // OpenAMS's AMS units: "AMS 2 Pro · ams1" (their names in the file are their control words)
    static bool isAms(const QJsonObject &p) { return p["is"].toString().startsWith(QLatin1String("unit/bambu-ams")); }
    QString niceName(const QJsonObject &p) const
    {
        // (the file's label, unless it is only the name made readable: "Ams1")
        const QString label = p["label"].toString().trimmed();
        if (!isAms(p) || (!label.isEmpty() && label != human(p["id"].toString())))
            return v.partName(p);
        QString model = v.typeOf(p["is"].toString())["name"].toString();
        model.remove(QStringLiteral("Bambu Lab "));
        return QStringLiteral("%1 · %2").arg(model, p["id"].toString());
    }
    QJsonObject amsUnit(const QString &pid) const
    {
        for (const auto &x : v.data["openams"].toObject()["units"].toArray())
            if (x.toObject()["name"].toString() == pid)
                return x.toObject();
        return {};
    }
    TreeRow *partRow(const QJsonObject &p, const QString &conn, int depth)
    {
        const QString pid = p["id"].toString();
        const int bays = amsUnit(pid)["bays"].toInt();
        // (OpenAMS's chain nests deep: its rows leave out the kit's tag, which the detail shows, to keep their names whole)
        QList<Tag> tags = tagsOf(p);
        if (p["kit"].toString() == QLatin1String("openams/cortex-bridge"))
            tags.removeIf([](const Tag &t) { return t.kind == Tag::Kit; });
        TreeRow *r = row(QStringLiteral("part:") + pid, conn, niceName(p), bays ? (bays == 1 ? tr("1 bay") : tr("%1 bays").arg(bays)) : QString(), tags, depth);
        r->off = !p["enabled"].toBool(true) || v.boardOff(v.boardOf(p));
        r->struck = !p["enabled"].toBool(true);
        r->warn = !v.findingsOf(pid).isEmpty();
        r->setToolTip(tr("%1 · in the file as %2").arg(p["name"].toString(), pid));
        return r;
    }
    // the parts on a part's ports, and theirs (a Cortex Bridge's buffer, the AMS chain behind it)
    void subParts(const QJsonObject &p, int depth)
    {
        if (depth > 8)
            return;
        for (const QJsonObject &q : v.parts())
            if (v.hostPart(q) == p["id"].toString()) {
                if (matches(q))
                    partRow(q, v.on(q).section('.', 1), depth);
                subParts(q, depth + 1);
            }
    }
    void placedUnder(const QString &pid, QSet<QString> &placed, int depth = 0) const
    {
        if (depth > 8)
            return;
        for (const QJsonObject &q : v.parts())
            if (v.hostPart(q) == pid) {
                placed.insert(q["id"].toString());
                placedUnder(q["id"].toString(), placed, depth + 1);
            }
    }
    QString mechWords() const
    {
        const QJsonObject m = v.file()["mechanics"].toObject();
        QString kin = m["kinematics"].toObject()["type"].toString();
        kin = kin == "corexy" ? QStringLiteral("CoreXY") : kin == "cartesian" ? tr("Cartesian") : kin == "corexz" ? QStringLiteral("CoreXZ") : human(kin);
        const QJsonArray bed = m["bodies"].toObject()["bed"].toObject()["size"].toArray();
        return bed.size() == 2 ? tr("%1 · bed %2 × %3 mm").arg(kin, num(bed[0].toDouble()), num(bed[1].toDouble())) : kin;
    }

    void buildTree()
    {
        const int at = treeArea->verticalScrollBar()->value();
        clear(rows);
        rowList.clear();
        if (byUse)
            treeByUse();
        else
            treeByBoard();
        rows->addStretch(1);
        bool found = false;
        for (TreeRow *r : std::as_const(rowList))
            found = found || r->key == picked;
        if (!found && filter.isEmpty()) {
            picked.clear();
            for (TreeRow *r : std::as_const(rowList))
                if (picked.isEmpty() && r->key.startsWith(QStringLiteral("part:")))
                    picked = r->key;
        }
        for (TreeRow *r : std::as_const(rowList))
            r->setChecked(r->key == picked);
        QTimer::singleShot(0, treeArea, [this, at] { treeArea->verticalScrollBar()->setValue(at); });
    }

    void treeByBoard()
    {
        const bool all = filter.trimmed().isEmpty();
        if (all && !v.file()["mechanics"].toObject().isEmpty())
            row(QStringLiteral("mech"), QString(), tr("Mechanics"), mechWords(), {}, 0, true);
        QSet<QString> placed;
        for (const QString &b : v.boards()) {
            const bool host = v.isHost(b), off = v.boardOff(b);
            QList<Tag> bt;
            if (host)
                bt << Tag{Tag::Emu, tr("emulated")};
            if (off)
                bt << Tag{Tag::Off, tr("disabled")};
            // (with a filter: only boards with a part that matches)
            bool any = all;
            for (const QJsonObject &p : v.parts())
                any = any || (v.boardOf(p) == b && matches(p));
            if (!any)
                continue;
            TreeRow *head = row(QStringLiteral("board:") + b, QString(), v.boardName(b), v.boardWhat(b), bt, 0, true);
            head->off = off;
            head->fold = true;
            head->folded = folded.contains(b) && all;
            head->onFold = [this, b] {
                folded.contains(b) ? (void)folded.remove(b) : (void)folded.insert(b);
                buildTree();
            };
            if (head->folded) {
                for (const QJsonObject &p : v.parts())
                    if (v.boardOf(p) == b)
                        placed.insert(p["id"].toString());
                continue;
            }
            if (all)
                for (const QJsonObject &c : v.chips()) {
                    if (c["board"].toString() != b)
                        continue;
                    const QString run = c["run"].toString();
                    bool coff = run.isEmpty();
                    for (const auto &x : v.file()["off"].toArray())
                        coff = coff || (x.toObject()["board"].toString() == b && x.toObject()["chip"].toString() == c["name"].toString());
                    QList<Tag> ct;
                    if (coff)
                        ct << Tag{Tag::Off, tr("disabled")};
                    else
                        ct << Tag{run == "simulated" ? Tag::Sim : Tag::Emu, run == "simulated" ? tr("simulated") : tr("emulated")};
                    TreeRow *r = row(QStringLiteral("chip:%1.%2").arg(b, c["name"].toString()), tr("chip"),
                                     tr("Controller chip %1 · %2").arg(c["name"].toString(), c["family"].toString().toUpper()), QString(), ct, 1);
                    r->off = coff || off;
                }
            int free = 0;
            for (const QJsonObject &c : v.connectorsOf(b)) {
                const QString type = c["type"].toString();
                if (type == "uart" || type == "line")
                    continue;
                bool some = false;
                for (const QJsonObject &p : v.parts()) {
                    if (v.on(p) != c["where"].toString() || !v.hostPart(p).isEmpty())
                        continue;
                    some = true;
                    placed.insert(p["id"].toString());
                    if (matches(p))
                        partRow(p, c["name"].toString(), 1);
                    subParts(p, 2);
                    placedUnder(p["id"].toString(), placed);
                }
                free += !some;
            }
            QList<QJsonObject> raw;
            for (const QJsonObject &p : v.parts())
                if (v.rawPin(p) && v.on(p).section('.', 0, 0) == b) {
                    raw << p;
                    placed.insert(p["id"].toString());
                }
            bool rawHead = false;
            for (const QJsonObject &p : std::as_const(raw)) {
                if (!matches(p))
                    continue;
                if (!rawHead) {
                    rawHead = true;
                    row(QString(), QString(), tr("On raw pins"), QString(), {}, 1)->quiet = true;
                }
                partRow(p, v.connName(p), 1);
            }
            if (free && all)
                row(QString(), QString(), free == 1 ? tr("(1 free connector)") : tr("(%1 free connectors)").arg(free), QString(), {}, 1)->quiet = true;
        }
        // mounted, with no wires: the lever, the frame's regions
        QList<QJsonObject> mounted;
        for (const QJsonObject &p : v.parts())
            if (v.on(p).isEmpty() && !placed.contains(p["id"].toString())) {
                mounted << p;
                placed.insert(p["id"].toString());
            }
        bool mh = false;
        for (const QJsonObject &p : std::as_const(mounted)) {
            if (!matches(p))
                continue;
            if (!mh) {
                mh = true;
                row(QString(), QString(), tr("No wires"), tr("mounted on the head or the frame"), {}, 0, true)->quiet = false;
            }
            partRow(p, p["mount"].toString() == "head" ? tr("head") : p["mount"].toString() == "bed" ? tr("bed") : tr("frame"), 1);
        }
        // (a part whose place names no board of the file: listed, so that it can be moved)
        for (const QJsonObject &p : v.parts())
            if (!placed.contains(p["id"].toString()) && v.boards().contains(v.boardOf(p)) == false && matches(p))
                partRow(p, tr("nowhere"), 0)->off = true;
    }

    static QString useOf(const QString &kind)
    {
        static const QHash<QString, const char *> use{{"motor", "Motion"}, {"driver", "Motion"}, {"endstop", "Motion"}, {"heater", "Heat"}, {"thermistor", "Heat"},
                                                      {"probe", "Sensing"}, {"sensor", "Sensing"}, {"load-cell", "Sensing"}, {"accel", "Sensing"},
                                                      {"filament", "Filament"}, {"unit", "Filament"}, {"adapter", "Filament"}, {"fan", "Cooling"},
                                                      {"net", "Network"}, {"led", "Lights, sound and screen"}, {"sound", "Lights, sound and screen"},
                                                      {"display", "Lights, sound and screen"}};
        return use.contains(kind) ? tr(use.value(kind)) : tr("Other");
    }
    void treeByUse()
    {
        const QStringList order{tr("Motion"), tr("Heat"), tr("Sensing"), tr("Filament"), tr("Cooling"), tr("Network"), tr("Lights, sound and screen"), tr("Other")};
        for (const QString &g : order) {
            QList<QJsonObject> ps;
            for (const QJsonObject &p : v.parts())
                if (useOf(p["kind"].toString()) == g && matches(p))
                    ps << p;
            if (ps.isEmpty())
                continue;
            row(QString(), QString(), g, QString::number(ps.size()), {}, 0, true)->quiet = false;
            for (const QJsonObject &p : std::as_const(ps))
                partRow(p, v.on(p).isEmpty() ? p["mount"].toString(tr("frame")) : v.connName(p), 1);
        }
        if (filter.trimmed().isEmpty() && !v.chips().isEmpty()) {
            row(QString(), QString(), tr("Controller chips"), QString(), {}, 0, true)->quiet = false;
            for (const QJsonObject &c : v.chips()) {
                const QString run = c["run"].toString();
                row(QStringLiteral("chip:%1.%2").arg(c["board"].toString(), c["name"].toString()), c["name"].toString(), v.boardName(c["board"].toString()), QString(),
                    {Tag{run == "simulated" ? Tag::Sim : run.isEmpty() ? Tag::Off : Tag::Emu, run.isEmpty() ? tr("disabled") : run == "simulated" ? tr("simulated") : tr("emulated")}}, 1);
            }
        }
    }
    void setByUse(bool on)
    {
        byUse = on;
        boardsView->setChecked(!on);
        useView->setChecked(on);
        buildTree();
    }

    // ---- the detail

    QLabel *section(QVBoxLayout *l, const QString &t)
    {
        auto *w = words(t, shell::look().text, QFont::DemiBold);
        w->setContentsMargins(0, 6, 0, 0);
        l->addWidget(rule());
        l->addWidget(w);
        return w;
    }
    QGridLayout *pairs(QVBoxLayout *l)
    {
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(18);
        g->setVerticalSpacing(7);
        g->setColumnMinimumWidth(0, 130);
        g->setColumnStretch(1, 1);
        l->addLayout(g);
        return g;
    }
    void titleOf(QVBoxLayout *l, const QString &name, const QList<Tag> &tags, const QString &line)
    {
        const shell::Look lk = shell::look();
        auto *h = new QHBoxLayout;
        h->setSpacing(10);
        auto *t = words(name, lk.text, QFont::DemiBold, 1.35);
        t->setObjectName(QStringLiteral("hwDetailTitle"));
        h->addWidget(t);
        if (!tags.isEmpty())
            h->addWidget(new Tags(tags), 0, Qt::AlignVCenter);
        h->addStretch(1);
        l->addLayout(h);
        if (!line.isEmpty())
            l->addWidget(words(line, lk.soft));
    }
    void footOf(QVBoxLayout *l, const QString &html)
    {
        auto *w = rich(html, shell::look().softer);
        w->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->addSpacing(4);
        l->addWidget(w);
    }

    void buildDetail()
    {
        auto *box = new QWidget;
        auto *l = new QVBoxLayout(box);
        l->setContentsMargins(18, 14, 18, 14);
        l->setSpacing(9);
        const QString kind = picked.section(':', 0, 0), what = picked.section(':', 1);
        if (kind == "part" && !v.part(what).isEmpty())
            partDetail(l, v.part(what));
        else if (kind == "board")
            boardDetail(l, what);
        else if (kind == "chip" && hooks.chipDetail)
            hooks.chipDetail(l, what.section('.', 0, 0), what.section('.', 1));
        else if (kind == "mech")
            mechDetail(l);
        else
            l->addWidget(words(tr("Choose a part, a board or a chip on the left to see it here."), shell::look().soft));
        l->addStretch(1);
        detailArea->setWidget(box);
    }

    // the row of a part's value: its editor, unit, marks
    void valueRow(QGridLayout *g, int row, const QJsonObject &p, const QString &key, const QJsonObject &d)
    {
        const shell::Look l = shell::look();
        const QString pid = p["id"].toString();
        const QJsonObject set = p["set"].toObject();
        const bool isSet = set.contains(key);
        const QJsonValue now = isSet ? set[key] : d["default"];
        const bool off = !p["enabled"].toBool(true);
        const bool refusedHere = refusedField == key;
        auto *label = words(human(key), l.soft);
        label->setToolTip(d["about"].toString());
        g->addWidget(label, row, 0, Qt::AlignTop | Qt::AlignLeft);
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        QWidget *editor;
        auto send = [this, pid, key](const QString &value) { runOp(QJsonObject{{"op", "set"}, {"part", pid}, {"values", QJsonObject{{key, value}}}}, nullptr, key, value); };
        const QJsonArray values = d["values"].toArray();
        if (values.size() > 1) {
            auto *c = new QComboBox;
            for (const auto &x : values)
                c->addItem(valueText(x));
            c->setCurrentIndex(qMax(0, c->findText(valueText(now))));
            connect(c, &QComboBox::activated, this, [c, send, was = valueText(now)] {
                if (c->currentText() != was)
                    send(c->currentText());
            });
            editor = c;
        } else if (values.size() == 1) {
            editor = words(valueText(now), l.text);
        } else {
            auto *e = new QLineEdit(refusedHere ? refusedTyped : valueText(now).replace(QStringLiteral(" – "), QStringLiteral(", ")));
            e->setMaximumWidth(now.isString() && valueText(now).size() > 14 ? 320 : 130);
            const QString was = e->text();
            connect(e, &QLineEdit::editingFinished, this, [this, e, send, was, refusedHere] {
                const QString t = e->text().trimmed();
                if (t != was && !t.isEmpty()) {
                    QString val = t;
                    val.remove(' ');
                    send(val.contains(',') ? val : t);
                } else if (refusedHere) {
                    refusedField.clear();
                    QTimer::singleShot(0, this, [this] { buildDetail(); });
                }
            });
            editor = e;
        }
        editor->setObjectName(QStringLiteral("hwField:") + key);
        editor->setAccessibleName(human(key));
        editor->setEnabled(!off || values.size() == 1);
        editor->setToolTip(d["about"].toString());
        h->addWidget(editor);
        if (!d["unit"].toString().isEmpty())
            h->addWidget(words(d["unit"].toString(), l.soft));
        // where the figure comes from, if the file says: guessed, inferred, from printer.cfg, measured, or a remark
        const QString mark = p["marks"].toObject()[key].toString();
        if (!mark.isEmpty())
            h->addWidget(markTag(mark, modelWord(), p["note"].toString()));
        QString hint;
        if (!isSet)
            hint = tr("from the type");
        else if (set[key] != d["default"] && !d["default"].isNull())
            hint = tr("the type's is %1").arg(valueText(d["default"]));
        if (!p["not_used"].toObject()[key].toString().isEmpty()) {
            auto *u = words(tr("not used by today's simulated machine"), l.softer);
            u->setToolTip(p["not_used"].toObject()[key].toString());
            h->addWidget(u);
        } else if (!hint.isEmpty()) {
            h->addWidget(words(hint, l.softer));
        }
        h->addStretch(1);
        auto *cell = new QVBoxLayout;
        cell->setSpacing(3);
        cell->addLayout(h);
        if (refusedHere) {
            QString why = refusedWhy.trimmed();
            if (why.contains('\n') && why.section('\n', 0, 0).contains(QStringLiteral("nothing was changed")))
                why = why.section('\n', 1).trimmed();
            auto *r = words(tr("Not changed: %1").arg(why), l.waitText);
            r->setTextInteractionFlags(Qt::TextSelectableByMouse);
            cell->addWidget(r);
        }
        g->addLayout(cell, row, 1);
    }

    // the marks of a part on figures that are no value of its type (where it is on its axis, its mount): a row each
    int otherMarks(QGridLayout *g, int row, const QJsonObject &p, const QJsonObject &params)
    {
        const QJsonObject marks = p["marks"].toObject();
        for (auto it = marks.begin(); it != marks.end(); ++it) {
            if (params.contains(it.key()) || !it.value().isString())
                continue;
            g->addWidget(words(human(it.key()), shell::look().soft), row, 0, Qt::AlignTop | Qt::AlignLeft);
            auto *h = new QHBoxLayout;
            h->addWidget(markTag(it.value().toString(), modelWord(), p["note"].toString()));
            h->addStretch(1);
            g->addLayout(h, row++, 1);
        }
        return row;
    }

    // a figure with its mark beside it, for a table's cell
    static QWidget *marked(const QString &text, const QString &mark, const QColor &color)
    {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(6);
        auto *t = words(text, color);
        t->setWordWrap(false);
        h->addWidget(t);
        if (!mark.isEmpty())
            h->addWidget(markTag(mark));
        h->addStretch(1);
        return w;
    }

    // what printer.cfg says of a part, in a sentence (coloured)
    QString cfgState(const QJsonObject &p) const
    {
        const shell::Look l = shell::look();
        const QString pid = p["id"].toString(), cfg = p["cfg"].toString(), kind = p["kind"].toString();
        if (kind == "net")
            return tr("Not in printer.cfg: the printer's own system uses it.").toHtmlEscaped();
        if (!checked())
            return tr("Not checked yet: the printer hasn't been started since it was made.").toHtmlEscaped();
        QStringList out;
        for (const QJsonObject &f : v.findingsOf(pid)) {
            if (f["class"].toString() == "unused") {
                out << tr("No section in printer.cfg mentions it yet. Config lines… gives the lines, for you to paste in.").toHtmlEscaped();
            } else {
                QString s = f["says"].toString().isEmpty() ? QString() : k(f["says"].toString()) + QStringLiteral(" ");
                if (!f["line"].isNull())
                    s += tr("(line %1)").arg(f["line"].toInt()) + QStringLiteral(": ");
                out << QStringLiteral("<span style=\"color: %1;\">%2%3</span>").arg(l.badText.name(), s, f["what"].toString().toHtmlEscaped());
            }
        }
        if (!out.isEmpty())
            return out.join(QStringLiteral("<br>"));
        const QString is = p["is"].toString();
        if (isAms(p))
            return tr("Not in printer.cfg: OpenAMS's installer, run on the printer, writes its [mcu] and [oams] sections into oams.cfg.").toHtmlEscaped();
        if (is == QLatin1String("adapter/cortex-bridge") || is == QLatin1String("filament/ams-buffer") || is == QLatin1String("filament/ams-splitter"))
            return tr("Not in printer.cfg: OpenAMS's installer, run on the printer, finds it and writes oams.cfg.").toHtmlEscaped();
        if (p["kit"].toString() == QLatin1String("openams/cortex-bridge"))
            return tr("Not in printer.cfg: OpenAMS's macros cut with it. Put the same place in oams.cfg (pre_cut, cut and post_cut).").toHtmlEscaped();
        if (!p["kit"].toString().isEmpty() && (kind == "unit" || kind == "adapter" || kind == "frame" || p["is"].toString() == "filament/struck-lever"))
            return tr("Not in printer.cfg: SimpleAF's AFC add-on writes its own configuration for the kit.").toHtmlEscaped();
        if (kind == "frame" || kind == "unit" || kind == "adapter" || p["pins"].toArray().isEmpty())
            return tr("Nothing in printer.cfg for it: it isn't wired to a chip Klipper drives.").toHtmlEscaped();
        if (!p["enabled"].toBool(true))
            return tr("Disabled: printer.cfg isn't checked for it.").toHtmlEscaped();
        return QStringLiteral("<span style=\"color: %1;\">%2</span>").arg(l.okText.name(), tr("[%1] matches").arg(cfg).toHtmlEscaped());
    }

    void partDetail(QVBoxLayout *l, const QJsonObject &p)
    {
        const shell::Look lk = shell::look();
        const QString pid = p["id"].toString();
        const bool off = !p["enabled"].toBool(true);
        QStringList what{v.typeOf(p["is"].toString())["name"].toString(p["name"].toString())};
        if (p["drives"].isString())
            what << (p["drives"].toString() == "e" ? tr("pushes the filament") : tr("moves the %1 axis").arg(p["drives"].toString().toUpper()));
        if (p["senses"].isString())
            what << tr("measures the %1").arg(inSentence(v.partName(p["senses"].toString())));
        if (p["is"].toString() == QLatin1String("adapter/cortex-bridge"))
            what = QStringList{tr("OpenAMS's USB board for Bambu Lab AMS units. Klipper never talks to it directly: OpenAMS's relay gives each AMS its own serial port, and each AMS answers as a Klipper MCU.")};
        titleOf(l, niceName(p), tagsOf(p), what.join(QStringLiteral(" · ")));
        // Connection
        section(l, tr("Connection"));
        QGridLayout *g = pairs(l);
        int r = 0;
        const QString on = v.on(p);
        g->addWidget(words(on.isEmpty() ? tr("Mounted") : tr("Plugged into"), lk.soft), r, 0);
        auto *wh = new QHBoxLayout;
        wh->setSpacing(10);
        auto *ww = words(v.whereWords(p), lk.text);
        ww->setWordWrap(false);
        wh->addWidget(ww);
        const QJsonObject type = v.typeOf(p["is"].toString());
        if (!on.isEmpty() && v.hostPart(p).isEmpty() && places(v, type, pid, true).size() > 1) {
            auto *mv = button(tr("Move…"), "small");
            mv->setObjectName(QStringLiteral("hwMove"));
            connect(mv, &QPushButton::clicked, this, [this, pid] { moveSheet(pid); });
            wh->addWidget(mv);
        }
        wh->addStretch(1);
        g->addLayout(wh, r++, 1);
        QStringList pins;
        for (const auto &x : p["pins"].toArray())
            pins << x.toString();
        const QJsonObject conn = v.connector(on);
        if (!pins.isEmpty()) {
            g->addWidget(rich(k(pins.join(QStringLiteral(" · ")) + (conn["chip"].toString().isEmpty() && !v.rawPin(p) ? QString() : tr("  · chip %1").arg(v.rawPin(p) ? on.section('.', 1, 1) : conn["chip"].toString())))), r++, 1);
        }
        if (!p["feeds_from"].toString().isEmpty()) {
            g->addWidget(words(tr("Fed from"), lk.soft), r, 0);
            g->addWidget(words(v.partName(p["feeds_from"].toString()), lk.text), r++, 1);
        }
        if (!p["kit"].toString().isEmpty()) {
            g->addWidget(words(tr("Came with"), lk.soft), r, 0);
            auto *kh = new QHBoxLayout;
            auto *kw = words(kitFull(p["kit"].toString()), lk.text);
            kw->setWordWrap(false);
            kh->addWidget(kw);
            auto *rk = button(tr("Remove kit…"), "small");
            connect(rk, &QPushButton::clicked, this, [this, kit = p["kit"].toString()] { removeKit(kit); });
            kh->addWidget(rk);
            kh->addStretch(1);
            g->addLayout(kh, r++, 1);
        } else if (!p["feeds_from"].toString().isEmpty() && p["kind"].toString() == "filament") {
            g->addWidget(words(tr("This is the head's own filament sensor; the kit took it over. Removing the kit gives it back its own settings."), lk.softer), r++, 1);
        }
        // OpenAMS's bridge and its AMS units: how they run, what the running bridge says, the chain
        if (p["is"].toString() == QLatin1String("adapter/cortex-bridge"))
            bridgeDetail(l);
        else if (isAms(p))
            amsDetail(l, p);
        // Values
        const QJsonObject params = p["params"].toObject();
        if (!params.isEmpty() || p["run"].isString()) {
            section(l, p["is"].toString() == "frame/region" ? tr("Where it is") : tr("Values"));
            QGridLayout *vg = pairs(l);
            int vr = 0;
            for (auto it = params.begin(); it != params.end(); ++it)
                if (!(isAms(p) && it.key() == "serial"))     // (an AMS's serial: with the bridge, above)
                    valueRow(vg, vr++, p, it.key(), it.value().toObject());
            vr = otherMarks(vg, vr, p, params);
            if (p["run"].isString()) {
                vg->addWidget(words(tr("Runs as"), lk.soft), vr, 0);
                auto *c = new QComboBox;
                c->setObjectName(QStringLiteral("hwField:run"));
                c->addItem(tr("Model (lighter, less faithful)"), QStringLiteral("model"));
                c->addItem(tr("Emulated firmware"), QStringLiteral("emulated"));
                c->setCurrentIndex(p["run"].toString() == "emulated" ? 1 : 0);
                connect(c, &QComboBox::activated, this, [this, c, pid, was = p["run"].toString()] {
                    if (c->currentData().toString() != was)
                        runOp(QJsonObject{{"op", "set"}, {"part", pid}, {"values", QJsonObject{{"run", c->currentData().toString()}}}}, nullptr, QStringLiteral("run"), c->currentData().toString());
                });
                auto *rh = new QHBoxLayout;
                rh->addWidget(c);
                rh->addStretch(1);
                vg->addLayout(rh, vr++, 1);
            }
        }
        if (!p["note"].toString().isEmpty()) {
            auto *n = words(p["note"].toString(), lk.softer);
            n->setTextInteractionFlags(Qt::TextSelectableByMouse);
            l->addWidget(n);
        }
        // In printer.cfg
        section(l, tr("In printer.cfg"));
        auto *cs = rich(cfgState(p), lk.text);
        cs->setObjectName(QStringLiteral("hwCfgState"));
        l->addWidget(cs);
        // what today's runtime leaves out although the file has it
        for (const auto &nv : v.file()["not_carried"].toArray())
            if (nv.toString().startsWith(pid + QStringLiteral(" (")) && !off)
                l->addWidget(words(tr("Not simulated yet: %1.").arg(nv.toString().section(QStringLiteral("): "), 1).section(QStringLiteral(" - left out"), 0, 0)), lk.waitText));
        // what can be done
        auto *acts = new QHBoxLayout;
        acts->setSpacing(8);
        if (!p["cfg"].toString().isEmpty() && p["kind"].toString() != "net" && !p["pins"].toArray().isEmpty()) {
            auto *b = button(tr("Config lines…"), "plain");
            connect(b, &QPushButton::clicked, this, [this, pid] { linesSheet(pid); });
            acts->addWidget(b);
        }
        if (!ReplaceSheet::candidates(v, p).isEmpty()) {
            auto *b = button(tr("Replace…"), "plain");
            connect(b, &QPushButton::clicked, this, [this, pid] { replaceSheet(pid); });
            acts->addWidget(b);
        }
        auto *rn = button(tr("Rename…"), "plain");
        connect(rn, &QPushButton::clicked, this, [this, pid] { renameSheet(pid); });
        acts->addWidget(rn);
        if (off) {
            auto *e = button(tr("Enable again"), "main");
            connect(e, &QPushButton::clicked, this, [this, pid] { runOp(QJsonObject{{"op", "enable"}, {"what", pid}}); });
            acts->addWidget(e);
        } else {
            auto *d = button(tr("Disable, but keep it here"), "plain");
            connect(d, &QPushButton::clicked, this, [this, pid] { disable(pid); });
            acts->addWidget(d);
        }
        auto *rm = button(tr("Remove"), "danger", "hw");
        connect(rm, &QPushButton::clicked, this, [this, pid] { removePart(pid); });
        acts->addWidget(rm);
        acts->addStretch(1);
        l->addSpacing(4);
        l->addLayout(acts);
        if (off)
            l->addWidget(words(tr("Disabled: kept in the hardware file with its connections and values, but not built into the printer, as if not fitted. Its pins are free.")
                                   + (p["kind"].toString() == "net" ? QStringLiteral(" ") + tr("Its network can't be chosen in Settings while it is disabled.") : QString()),
                               lk.soft));
        const QString kp = v.klipperPin(p);
        QString foot = tr("Klipper: %1").arg(p["cfg"].toString().isEmpty() || p["pins"].toArray().isEmpty() ? tr("none") : k(QStringLiteral("[%1]").arg(p["cfg"].toString())));
        if (!kp.isEmpty())
            foot += tr(" · pin %1").arg(k(kp));
        foot += tr(" · in the file as %1").arg(k(pid));
        if (!p["line"].isNull())
            foot += tr(", line %1").arg(p["line"].toInt());
        footOf(l, foot);
    }

    // ---- OpenAMS: the Cortex Bridge and its AMS chain

    // words for the running printer's bridge (`scribbler control ID ...`): its cable, its 24 V, a unit's cable
    void controlNow(const QString &words)
    {
        const QByteArray i = id.toUtf8(), w = words.toUtf8();
        async(this, [i, w] { return take(nvm_control_json(i.constData(), w.constData())); }, [this](const QJsonObject &r) {
            if (!r["ok"].toBool())
                say(r["error"].toString(), true);
            QTimer::singleShot(600, this, [this] {
                if (hooks.refetch)
                    hooks.refetch();
            });
        });
    }

    static QString unitState(const QString &state)
    {
        if (state == "configured")
            return tr("online, configured by Klipper");
        if (state == "online")
            return tr("online");
        if (state == "offline")
            return tr("offline");
        if (state == "unplugged")
            return tr("cable unplugged");
        if (state == "shutdown")
            return tr("shut down");
        if (state == "next-start")
            return tr("plugged in at the next start");
        return QString();
    }

    QString relayWords(const QJsonObject &o) const
    {
        int online = 0;
        for (const auto &x : o["units"].toArray())
            online += x.toObject()["state"].toString() == "configured" || x.toObject()["state"].toString() == "online";
        const QString relay = o["relay"].toString();
        if (!o["running"].toBool())
            return tr("the printer is off");
        if (!o["plugged"].toBool())
            return tr("unplugged from the printer's USB");
        if (relay == "connected")
            return tr("connected, %1 AMS online").arg(online);
        if (relay == "open")
            return tr("its port is open, nothing said yet");
        return tr("not connected (is OpenAMS installed and its relay running?)");
    }

    void bridgeDetail(QVBoxLayout *l)
    {
        const shell::Look lk = shell::look();
        const QJsonObject o = v.data["openams"].toObject();
        if (o.isEmpty())
            return;
        const bool running = o["running"].toBool(), plugged = o["plugged"].toBool();
        section(l, tr("How it's run"));
        auto *rh = new QHBoxLayout;
        rh->setSpacing(8);
        auto *sim = button(tr("Simulated"), "pick", "hw");
        sim->setCheckable(true);
        sim->setChecked(true);
        sim->setEnabled(false);
        auto *emu = button(tr("Emulated"), "pick", "hw");
        emu->setEnabled(false);
        emu->setToolTip(tr("The bridge's own firmware is encrypted, and the AMS units' firmware is Bambu Lab's: neither can be emulated."));
        rh->addWidget(sim);
        rh->addWidget(emu);
        rh->addStretch(1);
        l->addLayout(rh);
        l->addWidget(words(tr("Simulated from OpenAMS's published protocol. The bridge's own firmware is encrypted, so it can't be emulated."), lk.soft));
        section(l, tr("The bridge"));
        QGridLayout *g = pairs(l);
        int r = 0;
        auto pair = [&](const QString &k, QWidget *w) {
            g->addWidget(words(k, lk.soft), r, 0);
            g->addWidget(w, r++, 1);
        };
        pair(tr("On USB"), rich(k(QStringLiteral("1a86:fe11 \"Cortex Bridge\""))));
        auto *serial = words(o["serial"].toString(), lk.text);
        serial->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pair(tr("Serial"), serial);
        pair(tr("Reports"), words(tr("lab firmware (no version number, no updates)"), lk.text));
        pair(tr("OpenAMS's relay"), words(relayWords(o), o["relay"].toString() == "connected" ? lk.okText : running ? lk.waitText : lk.text));
        auto *ph = new QHBoxLayout;
        ph->setSpacing(10);
        const bool power = o["power"].toBool();
        ph->addWidget(words(!running || !plugged ? tr("—") : power ? tr("on") : tr("off"), lk.text));
        if (running && plugged) {
            auto *b = button(power ? tr("Switch off") : tr("Switch on"), "small");
            b->setObjectName(QStringLiteral("hwBridgePower"));
            b->setToolTip(power ? tr("Cuts the bridge's 24 V supply: every AMS goes offline") : tr("Powers the AMS units again"));
            connect(b, &QPushButton::clicked, this, [this, power] { controlNow(power ? QStringLiteral("bridge=off") : QStringLiteral("bridge=on")); });
            ph->addWidget(b);
        }
        ph->addStretch(1);
        g->addWidget(words(tr("24 V supply"), lk.soft), r, 0);
        g->addLayout(ph, r++, 1);
        if (running) {
            auto *uh = new QHBoxLayout;
            uh->setSpacing(10);
            uh->addWidget(words(plugged ? tr("plugged in") : tr("unplugged"), plugged ? lk.text : lk.waitText));
            auto *b = button(plugged ? tr("Pull the cable") : tr("Plug it back in"), "small");
            b->setObjectName(QStringLiteral("hwBridgeUsb"));
            connect(b, &QPushButton::clicked, this, [this, plugged] { controlNow(plugged ? QStringLiteral("bridge_usb=out") : QStringLiteral("bridge_usb=in")); });
            uh->addWidget(b);
            uh->addStretch(1);
            g->addWidget(words(tr("USB cable"), lk.soft), r, 0);
            g->addLayout(uh, r++, 1);
        }
        // the chain
        const QJsonArray units = o["units"].toArray();
        const int max = o["max"].toInt(4);
        auto *head = section(l, tr("AMS chain"));
        head->setText(QStringLiteral("%1  <span style=\"color: %2; font-weight: normal;\">%3</span>")
                          .arg(tr("AMS chain").toHtmlEscaped(), lk.soft.name(), tr("in cable order, %1 of %2").arg(units.size()).arg(max).toHtmlEscaped()));
        head->setTextFormat(Qt::RichText);
        for (int i = 0; i < units.size(); i++) {
            const QJsonObject u = units[i].toObject();
            const QString name = u["name"].toString();
            auto *row = new QFrame;
            row->setObjectName(QStringLiteral("shellCard"));
            auto *h = new QHBoxLayout(row);
            h->setContentsMargins(10, 5, 8, 5);
            h->setSpacing(10);
            auto *n = words(QString::number(i + 1), lk.text, QFont::DemiBold);
            n->setFixedWidth(16);
            n->setAlignment(Qt::AlignCenter);
            h->addWidget(n);
            auto *link = button(QStringLiteral("%1 · %2").arg(u["model"].toString(), name), "link");
            link->setObjectName(QStringLiteral("hwAms:") + name);
            link->setStyleSheet(QStringLiteral("padding: 0;"));
            connect(link, &QPushButton::clicked, this, [this, name] { select(QStringLiteral("part:") + name); });
            h->addWidget(link);
            h->addWidget(words(u["bays"].toInt() == 1 ? tr("1 bay") : tr("%1 bays").arg(u["bays"].toInt()), lk.soft));
            auto *port = rich(k(QStringLiteral("/dev/oams/") + u["uid"].toString()));
            port->setWordWrap(false);
            h->addWidget(port);
            h->addStretch(1);
            const QString st = u["state"].toString();
            if (!st.isEmpty())
                h->addWidget(words(unitState(st), st == "configured" || st == "online" ? lk.okText : lk.waitText));
            if (running && plugged && st != "next-start") {
                const bool in = st != "unplugged";
                auto *b = button(in ? tr("Unplug") : tr("Plug in"), "small");
                b->setObjectName(QStringLiteral("hwAmsCable:") + name);
                b->setToolTip(in ? tr("Pulls its 6-pin cable: it and the AMS units behind it go offline") : tr("Plugs its 6-pin cable back in"));
                connect(b, &QPushButton::clicked, this, [this, name, in] { controlNow(name + (in ? QStringLiteral("=off") : QStringLiteral("=on"))); });
                h->addWidget(b);
            }
            l->addWidget(row);
        }
        if (units.isEmpty())
            l->addWidget(words(tr("No AMS behind it yet."), lk.soft));
        auto *acts = new QHBoxLayout;
        acts->setSpacing(8);
        auto *add = button(tr("Add an AMS…"), "plain");
        add->setObjectName(QStringLiteral("hwAddAms"));
        add->setEnabled(units.size() < max);
        if (units.size() >= max)
            add->setToolTip(tr("A Cortex Bridge takes up to %1 AMS units").arg(max));
        connect(add, &QPushButton::clicked, this, [this, add] {
            QMenu m(this);
            const QPair<QString, QString> models[] = {{"ams-2-pro", tr("Bambu Lab AMS 2 Pro (4 bays, dryer)")}, {"ams-ht", tr("Bambu Lab AMS HT (1 bay, dryer)")},
                                                      {"ams-1", tr("Bambu Lab AMS, first generation (4 bays)")}};
            for (const auto &x : models)
                connect(m.addAction(x.second), &QAction::triggered, this, [this, w = x.first] {
                    runOp(QJsonObject{{"op", "add-words"}, {"words", QJsonArray{w}}}, [this](const QJsonObject &r) { done(r); });
                });
            m.exec(add->mapToGlobal(QPoint(0, add->height())));
        });
        acts->addWidget(add);
        auto *order = button(tr("Change order…"), "plain");
        order->setObjectName(QStringLiteral("hwAmsOrder"));
        order->setEnabled(units.size() > 1);
        connect(order, &QPushButton::clicked, this, [this] { amsOrder(); });
        acts->addWidget(order);
        acts->addStretch(1);
        l->addSpacing(2);
        l->addLayout(acts);
        if (running)
            l->addWidget(words(tr("Changes to the bridge and its AMS units take effect at once: they plug in and out like the real ones."), lk.softer));
    }

    void amsDetail(QVBoxLayout *l, const QJsonObject &p)
    {
        const shell::Look lk = shell::look();
        const QJsonObject o = v.data["openams"].toObject();
        const QJsonObject u = amsUnit(p["id"].toString());
        if (o.isEmpty() || u.isEmpty()) {
            l->addWidget(words(tr("No Cortex Bridge reaches it: plug it into the buffer's AMS port or the OUT port of the AMS before it."), lk.waitText));
            return;
        }
        const QJsonArray units = o["units"].toArray();
        int at = 0;
        for (int i = 0; i < units.size(); i++)
            if (units[i].toObject()["name"] == u["name"])
                at = i;
        section(l, tr("Behind the Cortex Bridge"));
        QGridLayout *g = pairs(l);
        int r = 0;
        auto pair = [&](const QString &key, QWidget *w) {
            g->addWidget(words(key, lk.soft), r, 0);
            g->addWidget(w, r++, 1);
        };
        pair(tr("In the chain"), words(at == 0 ? tr("1st of %1, on the buffer's AMS port").arg(units.size())
                                               : tr("%1 of %2, behind %3").arg(at + 1).arg(units.size()).arg(units[at - 1].toObject()["name"].toString()), lk.text));
        pair(tr("The printer sees"), rich(k(QStringLiteral("/dev/oams/") + u["uid"].toString())));
        auto *serial = words(u["serial"].toString(), lk.text);
        serial->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pair(tr("Serial"), serial);
        if (!u["state"].toString().isEmpty())
            pair(tr("Now"), words(unitState(u["state"].toString()), u["state"].toString() == "configured" || u["state"].toString() == "online" ? lk.okText : lk.waitText));
        QStringList bays;
        const QJsonArray spools = u["spools"].toArray();
        for (int b = 0; b < spools.size(); b++) {
            const fil::Spool sp = fil::Spool::of(spools[b].toString());
            bays << (sp.none ? tr("%1: empty").arg(QChar('A' + b))
                             : tr("%1: %2, %3, %4 % · %5").arg(QChar('A' + b)).arg(sp.tagged ? fil::productName(sp.code, sp.material) : sp.material,
                                                                             fil::colourName(sp.colour).toLower()).arg(sp.percent)
                                   .arg(sp.tagged ? tr("Bambu tag %1").arg(sp.code) : tr("no tag")));
        }
        auto *bw = words(bays.join('\n'), lk.text);
        bw->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pair(spools.size() == 1 ? tr("Its bay") : tr("Its bays"), bw);
        l->addWidget(rich(tr("Change the spools in the printer window's Filament units view, or with %1").arg(k(QStringLiteral("scribbler control %1 %2a=…").arg(id, u["name"].toString()))), lk.softer));
    }

    // "Change order…": the AMS units in a new cable order, in one change
    void amsOrder()
    {
        const QJsonArray units = v.data["openams"].toObject()["units"].toArray();
        QDialog d(this);
        d.setWindowTitle(tr("Change the order of the AMS chain"));
        d.setStyleSheet(shell::sheet(shell::look()));
        auto *lay = new QVBoxLayout(&d);
        lay->setContentsMargins(18, 14, 18, 14);
        lay->addWidget(words(tr("The order the AMS units are cabled in, from the buffer. Each keeps its serial number, so OpenAMS's oams.cfg keeps working."), shell::look().soft));
        auto *list = new QListWidget;
        list->setObjectName(QStringLiteral("hwAmsOrderList"));
        for (const auto &x : units) {
            auto *it = new QListWidgetItem(QStringLiteral("%1 · %2").arg(x.toObject()["model"].toString(), x.toObject()["name"].toString()));
            it->setData(Qt::UserRole, x.toObject()["name"].toString());
            list->addItem(it);
        }
        list->setCurrentRow(0);
        list->setDragDropMode(QAbstractItemView::InternalMove);
        auto *h = new QHBoxLayout;
        h->addWidget(list, 1);
        auto *side = new QVBoxLayout;
        auto *up = button(tr("Move up"), "small"), *down = button(tr("Move down"), "small");
        auto move = [list](int by) {
            const int r = list->currentRow(), to = r + by;
            if (r < 0 || to < 0 || to >= list->count())
                return;
            list->insertItem(to, list->takeItem(r));
            list->setCurrentRow(to);
        };
        connect(up, &QPushButton::clicked, &d, [move] { move(-1); });
        connect(down, &QPushButton::clicked, &d, [move] { move(1); });
        side->addWidget(up);
        side->addWidget(down);
        side->addStretch(1);
        h->addLayout(side);
        lay->addLayout(h);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        bb->button(QDialogButtonBox::Ok)->setText(tr("Change the order"));
        connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        lay->addWidget(bb);
        if (d.exec() != QDialog::Accepted)
            return;
        QJsonArray order;
        for (int i = 0; i < list->count(); i++)
            order << list->item(i)->data(Qt::UserRole).toString();
        runOp(QJsonObject{{"op", "ams-order"}, {"order", order}}, [this](const QJsonObject &r) { done(r); });
    }

    // the note at the top: what the bridge waits for
    void bridgeNote()
    {
        const shell::Look l = shell::look();
        const QJsonObject o = v.data["openams"].toObject();
        if (o.isEmpty() || !o["running"].toBool())
            return;
        int online = 0;
        for (const auto &x : o["units"].toArray())
            online += x.toObject()["state"].toString() == "configured" || x.toObject()["state"].toString() == "online";
        if (!o["plugged"].toBool()) {
            auto *n = note(tr("<b>The Cortex Bridge is unplugged</b> from the printer's USB."));
            connect(noteButton(n, tr("Plug it back in")), &QPushButton::clicked, this, [this] { controlNow(QStringLiteral("bridge_usb=in")); });
            notes->addWidget(n);
        } else if (!o["power"].toBool()) {
            auto *n = note(tr("<b>The Cortex Bridge has no 24 V</b>, so its AMS units are off."));
            connect(noteButton(n, tr("Switch it on")), &QPushButton::clicked, this, [this] { controlNow(QStringLiteral("bridge=on")); });
            notes->addWidget(n);
        } else if (o["relay"].toString() == "connected") {
            auto *n = new QFrame;
            n->setObjectName(QStringLiteral("hwOk"));
            auto *h = new QHBoxLayout(n);
            h->setContentsMargins(12, 8, 10, 8);
            auto *w = rich(tr("<b>OpenAMS's relay is connected to the Cortex Bridge:</b> %1 AMS online.").arg(online), l.okText);
            w->setObjectName(QStringLiteral("hwBridgeNote"));
            h->addWidget(w, 1);
            notes->addWidget(n);
        } else {
            auto *n = note(tr("<b>The Cortex Bridge is waiting for OpenAMS's relay.</b> If OpenAMS isn't installed on this printer yet, install it from the printer's shell, as on a real printer:")
                           + QStringLiteral("<br>") + k(QStringLiteral("git clone https://github.com/OpenAMSOrg/openams.git ~/openams && cd ~/openams && ./install.sh")));
            n->findChild<QLabel *>()->setObjectName(QStringLiteral("hwBridgeNote"));
            notes->addWidget(n);
        }
    }

    QString kitFull(const QString &kit) const
    {
        return kit == "creality/k1-cfs-kit" ? tr("K1 Series CFS Upgrade Kit") : kit == "openams/cortex-bridge" ? tr("OpenAMS with a Cortex Bridge") : v.kitName(kit);
    }

    void boardDetail(QVBoxLayout *l, const QString &b)
    {
        const shell::Look lk = shell::look();
        const QJsonObject bo = v.board(b);
        const bool host = v.isHost(b), off = v.boardOff(b);
        int n = 0;
        for (const QJsonObject &p : v.parts())
            n += v.boardOf(p) == b;
        QList<Tag> t;
        if (off)
            t << Tag{Tag::Off, tr("disabled")};
        titleOf(l, v.boardName(b), t, tr("%1 · description rev %2. %3").arg(v.boardWhat(b)).arg(bo["rev"].toInt()).arg(n == 1 ? tr("1 part on it.") : tr("%1 parts on it.").arg(n)));
        section(l, tr("Connectors"));
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(16);
        g->setVerticalSpacing(5);
        g->addWidget(words(tr("Connector"), lk.soft), 0, 0);
        g->addWidget(words(tr("What it is"), lk.soft), 0, 1);
        g->addWidget(words(tr("On it"), lk.soft), 0, 2);
        int r = 1;
        for (const QJsonObject &c : v.connectorsOf(b)) {
            auto *name = words(c["name"].toString(), lk.text);
            name->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            g->addWidget(name, r, 0, Qt::AlignTop);
            QStringList pins;
            for (const auto &x : c["pins"].toArray())
                pins << x.toString();
            g->addWidget(rich(connectorKind(c["type"].toString()).toHtmlEscaped() + (pins.isEmpty() ? QString() : QStringLiteral("<br>") + k(pins.join(QStringLiteral(" · ")))), lk.text), r, 1);
            QStringList on;
            for (const QJsonObject &p : v.parts())
                if (v.on(p) == c["where"].toString())
                    on << v.partName(p);
            const bool line = c["type"].toString() == "uart" || c["type"].toString() == "line";
            g->addWidget(on.isEmpty() ? words(line ? tr("a line to another board") : tr("free"), lk.softer) : words(on.join(QStringLiteral(", ")), lk.text), r, 2, Qt::AlignTop);
            r++;
        }
        g->setColumnStretch(2, 1);
        l->addLayout(g);
        auto *acts = new QHBoxLayout;
        acts->setSpacing(8);
        if (!host) {
            auto *sw = button(tr("Swap for another board…"), "plain");
            connect(sw, &QPushButton::clicked, this, [this, b] { swapSheet(b); });
            acts->addWidget(sw);
        }
        if (host) {
            auto *d = button(tr("Disable, but keep it here"), "plain");
            d->setEnabled(false);
            acts->addWidget(d);
        } else if (off) {
            auto *e = button(tr("Enable again"), "main");
            connect(e, &QPushButton::clicked, this, [this, b] { runOp(QJsonObject{{"op", "enable"}, {"what", b}}); });
            acts->addWidget(e);
        } else {
            auto *d = button(tr("Disable, but keep it here"), "plain");
            connect(d, &QPushButton::clicked, this, [this, b] { disable(b); });
            acts->addWidget(d);
        }
        acts->addStretch(1);
        l->addSpacing(4);
        l->addLayout(acts);
        if (host)
            l->addWidget(words(tr("The printer's own computer can't be disabled: it runs Linux and Klipper."), lk.soft));
        if (off)
            l->addWidget(words(tr("Disabled with its chip and every part on it. Klipper finds no chip there and says so, as with the cable pulled."), lk.soft));
        footOf(l, tr("In the file as %1 · %2").arg(k(b), k(bo["is"].toString())));
    }

    void mechDetail(QVBoxLayout *l)
    {
        const shell::Look lk = shell::look();
        const QJsonObject m = v.file()["mechanics"].toObject();
        titleOf(l, tr("Mechanics"), {}, mechWords());
        section(l, tr("Axes"));
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(18);
        g->setVerticalSpacing(5);
        const QStringList heads{tr("Axis"), tr("Moves"), tr("Travel"), tr("A turn of its motor"), tr("At the ends")};
        for (int c = 0; c < heads.size(); c++)
            g->addWidget(words(heads[c], lk.soft), 0, c);
        int r = 1;
        const QJsonObject joints = m["joints"].toObject();
        QSet<QString> seen;         // the marks on this page
        for (auto it = joints.begin(); it != joints.end(); ++it) {
            const QJsonObject j = it.value().toObject();
            const QJsonArray range = j["range"].toArray();
            g->addWidget(words(it.key().toUpper(), lk.text, QFont::Medium), r, 0);
            g->addWidget(words(human(j["moves"].toString()), lk.text), r, 1);
            // (each figure with where it comes from, if the file says: "from printer.cfg" is Klipper's tuning, not a measurement)
            const QJsonObject marks = j["marks"].toObject();
            for (auto mk = marks.begin(); mk != marks.end(); ++mk)
                seen.insert(mk.value().toString());
            g->addWidget(marked(range.size() == 2 ? tr("%1 to %2 mm").arg(num(range[0].toDouble()), num(range[1].toDouble())) : QStringLiteral("—"), marks["range"].toString(), lk.text), r, 2);
            g->addWidget(marked(j["mm_per_rev"].isDouble() ? tr("%1 mm").arg(num(j["mm_per_rev"].toDouble())) : QStringLiteral("—"), marks["mm_per_rev"].toString(), lk.text), r, 3);
            g->addWidget(marked(j["hard_stops"].toBool() ? tr("hard stops") : QString(), marks["hard_stops"].toString(), lk.soft), r, 4);
            r++;
        }
        g->setColumnStretch(4, 1);
        l->addLayout(g);
        // the bodies' figures that carry a mark (a draft's bed size, inferred from the axes' travel)
        const QJsonObject bodies = m["bodies"].toObject();
        QGridLayout *bg = nullptr;
        int br = 0;
        for (auto it = bodies.begin(); it != bodies.end(); ++it) {
            const QJsonObject b = it.value().toObject(), marks = b["marks"].toObject();
            for (auto mk = marks.begin(); mk != marks.end(); ++mk) {
                if (!bg) {
                    section(l, tr("Bodies"));
                    bg = pairs(l);
                }
                bg->addWidget(words(tr("%1, %2").arg(human(it.key()), inSentence(human(mk.key()))), lk.soft), br, 0);
                const QJsonArray size = b[mk.key()].toArray();
                bg->addWidget(marked(mk.key() == "size" && size.size() == 2 ? tr("%1 × %2 mm").arg(num(size[0].toDouble()), num(size[1].toDouble())) : valueText(b[mk.key()]),
                                     mk.value().toString(), lk.text), br++, 1);
                seen.insert(mk.value().toString());
            }
        }
        // what the marks on this page mean, once each
        QStringList legend;
        for (const QString &mark : {QStringLiteral("guessed"), QStringLiteral("inferred"), QStringLiteral("from-config"), QStringLiteral("measured")})
            if (seen.contains(mark))
                legend << markMeans(mark);
        if (!legend.isEmpty()) {
            l->addSpacing(4);
            l->addWidget(words(legend.join(QStringLiteral("\n")), lk.softer));
        }
        if (!v.file()["holders"].toArray().isEmpty()) {
            l->addSpacing(6);
            l->addWidget(holderCard(v.file()["holders"].toArray(), v.file()["error"].toString().isEmpty(), [this](int tool, double x, double y) {
                runOp(QJsonObject{{"op", "holder"}, {"tool", tool}, {"x", x}, {"y", y}});
            }));
        }
    }

    // ---- the sheets

    void addSheet(const QString &item)
    {
        const QByteArray i = id.toUtf8();
        const QJsonObject kits = take(nvm_hw_do_json(i.constData(), "{\"op\":\"kits\"}"));
        const QJsonObject mods = take(nvm_mods_json(i.constData()));
        AddSheet s(this, v, id, kits["kits"].toArray(), mods);
        s.onDone = [this](const QJsonObject &r) { done(r); };
        if (!item.isEmpty())
            QTimer::singleShot(0, &s, [&s, item] { s.play(QStringLiteral("item"), item); });
        s.exec();
        if (!s.added.isEmpty()) {
            picked = QStringLiteral("part:") + s.added;
            if (hooks.refetch)
                hooks.refetch();
        }
    }
    void moveSheet(const QString &pid)
    {
        if (v.part(pid).isEmpty())
            return;
        MoveSheet s(this, v, id, pid);
        s.onDone = [this, pid](const QJsonObject &r) { done(r, QStringLiteral("part:") + pid); };
        s.exec();
    }
    void replaceSheet(const QString &pid)
    {
        if (v.part(pid).isEmpty() || ReplaceSheet::candidates(v, v.part(pid)).isEmpty())
            return;
        ReplaceSheet s(this, v, id, pid);
        s.onDone = [this, pid](const QJsonObject &r) { done(r, QStringLiteral("part:") + pid); };
        s.exec();
    }
    void swapSheet(const QString &b)
    {
        if (v.board(b).isEmpty() || v.isHost(b))
            return;
        SwapSheet s(this, v, id, b);
        s.onDone = [this, b](const QJsonObject &r) { done(r, QStringLiteral("board:") + b); };
        s.exec();
    }
    void linesSheet(const QString &pid)
    {
        LinesSheet s(this, v, id, pid);
        s.exec();
    }
    void renameSheet(const QString &pid)
    {
        if (v.part(pid).isEmpty())
            return;
        RenameSheet s(this, v, id, pid);
        s.onDone = [this](const QJsonObject &r) { done(r); };
        s.exec();
    }

    void removePart(const QString &pid)
    {
        const QJsonObject p = v.part(pid);
        if (p.isEmpty())
            return;
        const QString cfg = p["cfg"].toString();
        QStringList ps{tr("Remove the %1 from the printer?").arg(inSentence(v.partName(p)).toHtmlEscaped())};
        QString more = tr("It goes out of the hardware file. Undo or History brings it back.");
        if (!cfg.isEmpty() && !p["pins"].toArray().isEmpty())
            more += QStringLiteral(" ") + tr("printer.cfg's %1 then points at nothing: the config check will say so.").arg(k(QStringLiteral("[%1]").arg(cfg)));
        more += QStringLiteral(" ") + tr("To keep it in the file but not in the printer, use \"Disable, but keep it here\".");
        ps << more;
        if (ask(this, tr("Remove"), paras(ps), tr("Remove"), true))
            runOp(QJsonObject{{"op", "remove"}, {"part", pid}}, [this, b = v.boardOf(p)](const QJsonObject &r) {
                if (r["ok"].toBool() && !v.board(b).isEmpty())
                    picked = QStringLiteral("board:") + b;
            });
    }

    void removeKit(const QString &kit)
    {
        int n = 0;
        for (const QJsonObject &p : v.parts())
            n += p["kit"].toString() == kit;
        if (ask(this, tr("Remove the %1").arg(v.kitName(kit)),
                paras({(kit == QLatin1String("openams/cortex-bridge") ? tr("Takes out the %1 parts the %2 added.")
                                                                      : tr("Takes out the %1 parts the %2 added, and gives the head's own filament sensor back its own settings."))
                           .arg(n).arg(kitFull(kit).toHtmlEscaped()),
                       tr("Changes you made to those parts go with them. Undo brings the kit back.")}),
                tr("Remove the kit"), true))
            runOp(QJsonObject{{"op", "remove-kit"}, {"kit", kit}});
    }

    // a part, a board or a chip disabled, after saying what goes with it
    void disable(const QString &what)
    {
        const QJsonObject p = v.part(what);
        QString title, go = tr("Disable");
        QStringList ps;
        if (!p.isEmpty()) {
            title = tr("Disable the %1").arg(inSentence(v.partName(p)));
            ps << tr("It stays in the hardware file with its connections and values, but is not built into the printer from its next start, as if it were not fitted. Its pins are free. \"Enable again\" puts it back exactly.");
            if (p["kind"].toString() == "net")
                ps << tr("Its network can't be chosen in Settings while it is disabled: if the printer is set to use it, it won't start until you enable it again or choose another network.");
            if (p["kind"].toString() == "thermistor" && !p["senses"].toString().isEmpty())
                ps << QStringLiteral("<span style=\"color: %1;\">%2</span>").arg(shell::look().waitText.name(), tr("Without it Klipper stops with an error when the heater is used, as the real printer would."));
        } else if (!v.board(what).isEmpty()) {
            int n = 0;
            for (const QJsonObject &q : v.parts())
                n += v.boardOf(q) == what;
            const QString chip = v.chipOfBoard(what);
            title = tr("Disable the %1").arg(inSentence(v.boardName(what)));
            go = tr("Disable the board");
            ps << (chip.isEmpty() ? tr("Disables the board and the %1 parts on it. They stay in the file; \"Enable again\" puts them back.").arg(n)
                                  : tr("Disables the board, its controller chip and the %1 parts on it. They stay in the file; \"Enable again\" puts them back.").arg(n));
            ps << (chip.isEmpty() ? tr("Klipper then finds nothing there, as with the cable pulled.")
                                  : tr("Klipper then can't reach its chip (%1) and says so, as with the cable pulled.").arg(v.klipperPrefix(chip).isEmpty() ? chip : v.klipperPrefix(chip)));
        } else {
            return;
        }
        if (ask(this, title, paras(ps), go))
            runOp(QJsonObject{{"op", "disable"}, {"what", what}});
    }

    // a finding's one-step cure in plain words: "sets X motor's sense to -1"
    QString fixWords(const QJsonObject &f) const
    {
        QString t = f["fix"].toString();
        const QString pid = f["part"].toString();
        if (!pid.isEmpty() && !v.part(pid).isEmpty())
            t.replace(QRegularExpression(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(pid))), v.partName(pid));
        return t.left(1).toUpper() + t.mid(1);
    }

    void fixAll()
    {
        QStringList items;
        for (const auto &x : v.findings()) {
            const QJsonObject f = x.toObject();
            if (!f["acknowledged"].toBool() && !f["fix"].toString().isEmpty())
                items << QStringLiteral("<li>%1 <span style=\"color: %2;\">(%3)</span></li>").arg(fixWords(f).toHtmlEscaped(), shell::look().softer.name(), f["says"].toString().toHtmlEscaped());
        }
        if (items.isEmpty())
            return;
        if (ask(this, tr("Take everything the config expects"),
                tr("<p>The hardware file takes what printer.cfg says, for every finding with a one-step cure:</p><ul>%1</ul>").arg(items.join(QString()))
                    + paras({QString(), tr("printer.cfg is not touched. Findings without a one-step cure stay listed. Undo takes it all back in one step.")}).mid(7),
                items.size() == 1 ? tr("Change 1 thing") : tr("Change %1 things").arg(items.size()), false, 640))
            runOp(QJsonObject{{"op", "fix"}});
    }

    // ---- the lower tabs

    void showLower(const QString &key)
    {
        lowerKey = key;
        if (lowerTabs.contains(key))
            lowerTabs[key]->setChecked(true);
        buildLower();
    }

    QTreeWidget *table(const QStringList &heads)
    {
        auto *t = new QTreeWidget;
        t->setHeaderLabels(heads);
        t->setRootIsDecorated(false);
        t->setFrameShape(QFrame::NoFrame);
        t->setAlternatingRowColors(false);
        t->setUniformRowHeights(true);
        t->setSelectionMode(QAbstractItemView::SingleSelection);
        t->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        t->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        t->header()->setStretchLastSection(true);
        t->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
        const shell::Look l = shell::look();
        t->setStyleSheet(QStringLiteral("QTreeWidget { background: transparent; color: %1; } QHeaderView::section { background: transparent; color: %2; border: 0; border-bottom: 1px solid %3; padding: 4px 6px; }"
                                        "QTreeWidget::item { padding: 3px 2px; border-bottom: 1px solid %4; }")
                             .arg(l.text.name(), l.soft.name(), l.line.name(), shell::blend(l.card, l.line, 0.5).name()));
        return t;
    }
    static void fitTable(QTreeWidget *t)
    {
        for (int c = 0; c < t->columnCount() - 1; c++)
            t->resizeColumnToContents(c);
        int h = t->header()->height() + 4;
        const int row = t->sizeHintForRow(0) > 0 && t->topLevelItemCount() ? t->visualItemRect(t->topLevelItem(0)).height() : 26;
        for (int i = 0; i < t->topLevelItemCount(); i++) {
            h += t->sizeHintForRow(0) > 0 ? t->visualItemRect(t->topLevelItem(i)).height() : 26;
            // (an open group's rows: the pins tab's free pins)
            if (t->topLevelItem(i)->isExpanded())
                h += t->topLevelItem(i)->childCount() * qMax(row, 1);
        }
        t->setFixedHeight(qMax(h, 60));
    }

    void buildLower()
    {
        auto *box = new QWidget;
        auto *l = new QVBoxLayout(box);
        l->setContentsMargins(6, 8, 6, 8);
        l->setSpacing(6);
        const Counts c = counts();
        lowerTabs["check"]->setText(checked() ? tr("Config check (%1)").arg(c.problems + c.unused) : tr("Config check"));
        if (lowerKey == "parts")
            lowerParts(l);
        else if (lowerKey == "pins")
            lowerPins(l);
        else if (lowerKey == "buses")
            lowerBuses(l);
        else
            lowerCheck(l);
        l->addStretch(1);
        const int at = lowerArea->verticalScrollBar()->value();
        lowerArea->setWidget(box);
        QTimer::singleShot(0, lowerArea, [this, at] { lowerArea->verticalScrollBar()->setValue(at); });
    }

    void lowerParts(QVBoxLayout *l)
    {
        auto *t = table({tr("Part"), tr("What"), tr("Where"), tr("Klipper"), QString()});
        t->setObjectName(QStringLiteral("hwPartsTable"));
        const shell::Look lk = shell::look();
        for (const QJsonObject &p : v.parts()) {
            auto *it = new QTreeWidgetItem({v.partName(p), v.typeOf(p["is"].toString())["name"].toString(p["name"].toString()), v.whereWords(p),
                                            p["cfg"].toString().isEmpty() || p["pins"].toArray().isEmpty() ? QString() : QStringLiteral("[%1]").arg(p["cfg"].toString())});
            it->setData(0, Qt::UserRole, QStringLiteral("part:") + p["id"].toString());
            it->setForeground(1, lk.soft);
            it->setForeground(3, lk.softer);
            it->setFont(3, QFontDatabase::systemFont(QFontDatabase::FixedFont));
            if (!p["enabled"].toBool(true))
                for (int c = 0; c < 4; c++)
                    it->setForeground(c, lk.softer);
            t->addTopLevelItem(it);
            const QList<Tag> tg = tagsOf(p);
            if (!tg.isEmpty())
                t->setItemWidget(it, 4, new Tags(tg));
        }
        connect(t, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *it) { select(it->data(0, Qt::UserRole).toString()); });
        fitTable(t);
        l->addWidget(t);
    }

    void lowerPins(QVBoxLayout *l)
    {
        const shell::Look lk = shell::look();
        QString b = picked.startsWith(QStringLiteral("board:")) ? picked.mid(6) : picked.startsWith(QStringLiteral("chip:")) ? picked.mid(5).section('.', 0, 0)
                  : picked.startsWith(QStringLiteral("part:")) ? v.boardOf(v.part(picked.mid(5))) : QString();
        if (v.board(b).isEmpty())
            b = v.boards().contains(QStringLiteral("main")) ? QStringLiteral("main") : v.boards().value(1);
        l->addWidget(words(tr("%1: its connectors, then the chip's pins that are on no connector. Choose a board or a part above for another board.").arg(v.boardName(b)), lk.soft));
        auto *t = table({tr("Connector or pin"), tr("Kind"), tr("Pins"), tr("On it")});
        t->setObjectName(QStringLiteral("hwPinsTable"));
        const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        for (const QJsonObject &c : v.connectorsOf(b)) {
            QStringList pins, on;
            for (const auto &x : c["pins"].toArray())
                pins << x.toString();
            QString first;
            for (const QJsonObject &p : v.parts())
                if (v.on(p) == c["where"].toString()) {
                    on << v.partName(p);
                    if (first.isEmpty())
                        first = p["id"].toString();
                }
            const bool line = c["type"].toString() == "uart" || c["type"].toString() == "line";
            auto *it = new QTreeWidgetItem({c["name"].toString(), connectorKind(c["type"].toString()), pins.join(QStringLiteral(" · ")),
                                            on.isEmpty() ? (line ? tr("a line to another board") : tr("free")) : on.join(QStringLiteral(", "))});
            it->setFont(0, mono);
            it->setFont(2, mono);
            it->setForeground(2, lk.soft);
            if (on.isEmpty())
                it->setForeground(3, lk.softer);
            it->setData(0, Qt::UserRole, first.isEmpty() ? QString() : QStringLiteral("part:") + first);
            t->addTopLevelItem(it);
        }
        for (const auto &x : v.choices()["pins"].toArray()) {
            const QJsonObject cp = x.toObject();
            if (cp["board"].toString() != b)
                continue;
            // the chip's pins on no connector: the parts on them, then the free ones
            for (const QJsonObject &p : v.parts())
                if (v.rawPin(p) && v.on(p).section('.', 0, 1) == b + '.' + cp["chip"].toString()) {
                    auto *it = new QTreeWidgetItem({v.connName(p), tr("Raw pin"), tr("chip %1").arg(cp["chip"].toString()), v.partName(p)});
                    it->setFont(0, mono);
                    it->setData(0, Qt::UserRole, QStringLiteral("part:") + p["id"].toString());
                    t->addTopLevelItem(it);
                }
            // the free ones under one line, closed until asked for (a bare chip has a hundred of them)
            const QJsonArray freePins = cp["free"].toArray();
            QTreeWidgetItem *group = nullptr;
            if (!freePins.isEmpty()) {
                group = new QTreeWidgetItem({freePins.size() == 1 ? tr("1 free pin") : tr("%1 free pins").arg(freePins.size()), QString(), tr("chip %1").arg(cp["chip"].toString()), QString()});
                group->setForeground(0, lk.soft);
                group->setForeground(2, lk.soft);
                t->addTopLevelItem(group);
                group->setExpanded(openFree.contains(b + '.' + cp["chip"].toString()));
                group->setData(0, Qt::UserRole + 1, b + '.' + cp["chip"].toString());
            }
            for (const auto &y : freePins) {
                const QJsonObject f = y.toObject();
                auto *it = new QTreeWidgetItem({f["pin"].toString(), f["analog"].toBool() ? tr("Raw pin, analogue") : tr("Raw pin"), tr("chip %1").arg(cp["chip"].toString()), tr("free")});
                it->setFont(0, mono);
                it->setForeground(3, lk.softer);
                group->addChild(it);
            }
        }
        connect(t, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *it) {
            if (!it->data(0, Qt::UserRole).toString().isEmpty())
                select(it->data(0, Qt::UserRole).toString());
            else if (it->childCount())
                it->setExpanded(!it->isExpanded());
        });
        // (a group of free pins stays as it was left, open or closed, while the page is up)
        connect(t, &QTreeWidget::itemExpanded, this, [this, t](QTreeWidgetItem *it) {
            openFree.insert(it->data(0, Qt::UserRole + 1).toString());
            fitTable(t);
        });
        connect(t, &QTreeWidget::itemCollapsed, this, [this, t](QTreeWidgetItem *it) {
            openFree.remove(it->data(0, Qt::UserRole + 1).toString());
            fitTable(t);
        });
        t->setRootIsDecorated(true);
        fitTable(t);
        l->addWidget(t);
    }

    void lowerBuses(QVBoxLayout *l)
    {
        const shell::Look lk = shell::look();
        auto *t = table({tr("Kind"), tr("Between"), QString()});
        t->setObjectName(QStringLiteral("hwBusesTable"));
        auto side = [this](const QString &w) {
            const QString b = w.section('.', 0, 0);
            return v.board(b).isEmpty() ? w : QStringLiteral("%1 · %2").arg(v.boardName(b), w.section('.', 1));
        };
        for (const QJsonObject &c : v.chips())
            t->addTopLevelItem(new QTreeWidgetItem({tr("Serial line"), tr("Printer computer %1 ⇄ %2, chip %3").arg(c["serial"].toString(), v.boardName(c["board"].toString()), c["name"].toString()),
                                                    c["run"].toString().isEmpty() ? tr("disabled") : c["run"].toString()}));
        for (const auto &x : v.file()["nets"].toArray()) {
            const QJsonArray j = x.toObject()["join"].toArray();
            if (j.size() < 2)
                continue;
            const QString a = j[0].toString(), b = j[1].toString();
            // (the chips' serial lines are said above)
            if (v.isHost(a.section('.', 0, 0)) || v.isHost(b.section('.', 0, 0)))
                continue;
            t->addTopLevelItem(new QTreeWidgetItem({tr("Line"), QStringLiteral("%1 ⇄ %2").arg(side(a), side(b)), QString()}));
        }
        for (const QJsonObject &p : v.parts()) {
            const QJsonObject c = v.connector(v.on(p));
            const QString type = c["type"].toString();
            if (type == "usb") {
                QString chain = tr("Printer computer · USB ⇄ %1").arg(v.partName(p));
                for (const QJsonObject &q : v.parts())
                    if (v.hostPart(q) == p["id"].toString())
                        chain += QStringLiteral(" ⇄ %1 ⇄ %2").arg(v.on(q).section('.', 1), v.partName(q));
                t->addTopLevelItem(new QTreeWidgetItem({QStringLiteral("USB"), chain, p["enabled"].toBool(true) ? QString() : tr("disabled")}));
            } else if (type.startsWith(QStringLiteral("spi")) || type.startsWith(QStringLiteral("i2c"))) {
                QStringList pins;
                for (const auto &y : c["pins"].toArray())
                    pins << y.toString();
                t->addTopLevelItem(new QTreeWidgetItem({type.startsWith(QStringLiteral("spi")) ? QStringLiteral("SPI") : QStringLiteral("I²C"),
                                                        QStringLiteral("%1 ⇄ %2").arg(v.boardName(v.boardOf(p)), v.partName(p)), pins.join(QStringLiteral(" · "))}));
            } else if (type == "wifi") {
                t->addTopLevelItem(new QTreeWidgetItem({tr("Wi-Fi"), tr("Printer computer ⇄ %1").arg(v.partName(p)), p["enabled"].toBool(true) ? QString() : tr("disabled")}));
            }
        }
        for (int i = 0; i < t->topLevelItemCount(); i++)
            t->topLevelItem(i)->setForeground(2, lk.soft);
        fitTable(t);
        l->addWidget(t);
    }

    void lowerCheck(QVBoxLayout *l)
    {
        const shell::Look lk = shell::look();
        const QJsonObject check = v.file()["config_check"].toObject();
        auto *head = new QHBoxLayout;
        auto *hv = new QVBoxLayout;
        hv->setSpacing(2);
        const int files = int(check["files"].toArray().size());
        hv->addWidget(words(checked() ? (files > 1 ? tr("printer.cfg and %1 included files · checked %2").arg(files - 1).arg(check["source"].toString())
                                                   : tr("printer.cfg · checked %1").arg(check["source"].toString()))
                                      : tr("Not checked yet: %1.").arg(check["no_config"].toString(tr("the printer hasn't been started since it was made"))),
                            lk.text));
        hv->addWidget(words(tr("Nothing is written to printer.cfg. The printer runs from its hardware; this only says where the two disagree."), lk.soft));
        head->addLayout(hv, 1);
        auto *now = button(tr("Check now"), "small");
        now->setObjectName(QStringLiteral("hwCheckNow"));
        connect(now, &QPushButton::clicked, this, [this] { checkNow(); });
        head->addWidget(now, 0, Qt::AlignTop);
        l->addLayout(head);
        if (!checked())
            return;
        QList<QJsonObject> open, acked, noted;
        for (const auto &x : v.findings()) {
            const QJsonObject f = x.toObject();
            (f["acknowledged"].toBool() ? acked : f["class"].toString() == "note" ? noted : open) << f;
        }
        if (open.isEmpty()) {
            auto *ok = new QFrame;
            ok->setObjectName(QStringLiteral("hwOk"));
            auto *ol = new QHBoxLayout(ok);
            ol->setContentsMargins(12, 7, 12, 7);
            ol->addWidget(words(tr("No problems: printer.cfg agrees with this hardware."), lk.okText));
            l->addWidget(ok);
        }
        const QList<QPair<QString, QString>> classes{{"nostart", tr("Klipper won't start")}, {"wrong", tr("Will misbehave")}, {"disabled", tr("Disabled here, still in printer.cfg")},
                                                     {"nothing", tr("Nothing there")}, {"unused", tr("Not used by printer.cfg")}};
        auto *grid = new QGridLayout;
        grid->setHorizontalSpacing(12);
        grid->setVerticalSpacing(4);
        grid->setColumnStretch(2, 1);
        int r = 0;
        for (const auto &cls : classes) {
            QList<QJsonObject> g;
            for (const QJsonObject &f : std::as_const(open))
                if (f["class"].toString() == cls.first)
                    g << f;
            if (g.isEmpty())
                continue;
            const bool soft = cls.first == "unused";
            auto *gh = words(QStringLiteral("%1 %2 (%3)").arg(soft ? QStringLiteral("·") : QStringLiteral("!"), cls.second).arg(g.size()), soft ? lk.soft : lk.badText, QFont::DemiBold);
            gh->setContentsMargins(0, 8, 0, 2);
            grid->addWidget(gh, r++, 0, 1, 3);
            for (const QJsonObject &f : std::as_const(g)) {
                const QString key = f["key"].toString(), pid = f["part"].toString();
                auto *box = new QCheckBox;
                box->setObjectName(QStringLiteral("hwFindingPick:") + key);
                box->setChecked(opened.contains(QStringLiteral("sel:") + key));
                connect(box, &QCheckBox::toggled, this, [this, key](bool on) {
                    on ? (void)opened.insert(QStringLiteral("sel:") + key) : (void)opened.remove(QStringLiteral("sel:") + key);
                    if (QPushButton *b = findChild<QPushButton *>(QStringLiteral("hwAckSelected")))
                        b->setEnabled(std::any_of(opened.begin(), opened.end(), [](const QString &s) { return s.startsWith(QStringLiteral("sel:")); }));
                });
                grid->addWidget(box, r, 0, Qt::AlignTop);
                auto *what = new QVBoxLayout;
                what->setSpacing(1);
                if (!f["says"].toString().isEmpty())
                    what->addWidget(rich(k(f["says"].toString()).replace(QStringLiteral("color: %1;").arg(lk.softer.name()), QStringLiteral("color: %1;").arg(lk.text.name()))));
                else if (!pid.isEmpty())
                    what->addWidget(words(v.partName(pid), lk.text));
                if (!f["file"].toString().isEmpty())
                    what->addWidget(words(tr("%1, line %2").arg(f["file"].toString()).arg(f["line"].toInt()), lk.softer));
                grid->addLayout(what, r, 1, Qt::AlignTop);
                QString sentence = f["what"].toString();
                if (!pid.isEmpty() && !v.part(pid).isEmpty())
                    sentence.replace(QRegularExpression(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(pid))), inSentence(v.partName(pid)));
                sentence = sentence.left(1).toUpper() + sentence.mid(1);
                auto *sw = words(sentence, lk.text);
                sw->setTextInteractionFlags(Qt::TextSelectableByMouse);
                grid->addWidget(sw, r++, 2);
                auto *acts = new QHBoxLayout;
                acts->setSpacing(6);
                if (!f["fix"].toString().isEmpty()) {
                    auto *b = button(tr("Use what printer.cfg says"), "small");
                    b->setToolTip(tr("In the hardware file, never in printer.cfg: %1").arg(fixWords(f)));
                    connect(b, &QPushButton::clicked, this, [this, key] { runOp(QJsonObject{{"op", "fix"}, {"key", key}}); });
                    acts->addWidget(b);
                }
                if (cls.first == "unused" && !v.part(pid).isEmpty()) {
                    auto *b = button(tr("Config lines…"), "small");
                    connect(b, &QPushButton::clicked, this, [this, pid] { linesSheet(pid); });
                    acts->addWidget(b);
                    auto *rm = button(tr("Remove the part"), "small");
                    connect(rm, &QPushButton::clicked, this, [this, pid] { removePart(pid); });
                    acts->addWidget(rm);
                }
                if (!pid.isEmpty() && !v.part(pid).isEmpty()) {
                    auto *b = button(tr("Show the part"), "small");
                    connect(b, &QPushButton::clicked, this, [this, pid] { select(QStringLiteral("part:") + pid); });
                    acts->addWidget(b);
                }
                auto *ack = button(tr("Acknowledge"), "small");
                ack->setToolTip(tr("Known and meant: kept in the hardware file and not reported again"));
                connect(ack, &QPushButton::clicked, this, [this, key] { runOp(QJsonObject{{"op", "ack"}, {"key", key}}); });
                acts->addWidget(ack);
                acts->addStretch(1);
                grid->addLayout(acts, r++, 1, 1, 2);
            }
        }
        l->addLayout(grid);
        // notes, acknowledged, matching
        auto *links = new QHBoxLayout;
        links->setSpacing(16);
        auto link = [&](const QString &key, const QString &text) {
            auto *b = button((opened.contains(key) ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) + text, "link");
            b->setObjectName(QStringLiteral("hwCheckOpen:") + key);
            connect(b, &QPushButton::clicked, this, [this, key] { play(QStringLiteral("open"), key); });
            links->addWidget(b);
        };
        link(QStringLiteral("notes"), tr("Notes (%1)").arg(noted.size()));
        link(QStringLiteral("acked"), tr("Acknowledged (%1)").arg(acked.size()));
        links->addWidget(words(tr("Matching: %1").arg(check["agree"].toInt()), lk.soft));
        links->addStretch(1);
        l->addLayout(links);
        if (opened.contains(QStringLiteral("notes")))
            for (const QJsonObject &f : std::as_const(noted)) {
                auto *w = words(f["what"].toString(), lk.soft);
                w->setContentsMargins(16, 0, 0, 0);
                l->addWidget(w);
            }
        if (opened.contains(QStringLiteral("acked")))
            for (const QJsonObject &f : std::as_const(acked)) {
                auto *h = new QHBoxLayout;
                h->setContentsMargins(16, 0, 0, 0);
                auto *w = rich(k(f["says"].toString().isEmpty() ? v.partName(f["part"].toString()) : f["says"].toString()) + QStringLiteral(" &nbsp;") + f["what"].toString().toHtmlEscaped(), lk.softer);
                h->addWidget(w, 1);
                auto *un = button(tr("No longer acknowledge"), "small");
                connect(un, &QPushButton::clicked, this, [this, key = f["key"].toString()] { runOp(QJsonObject{{"op", "unack"}, {"key", key}}); });
                h->addWidget(un);
                l->addLayout(h);
            }
        // the foot: take everything, strict, acknowledge the chosen
        l->addWidget(rule());
        auto *foot = new QHBoxLayout;
        foot->setSpacing(10);
        bool anyFix = false;
        for (const QJsonObject &f : std::as_const(open))
            anyFix = anyFix || !f["fix"].toString().isEmpty();
        auto *all = button(tr("Take everything the config expects…"), "plain");
        all->setEnabled(anyFix);
        connect(all, &QPushButton::clicked, this, [this] { fixAll(); });
        foot->addWidget(all);
        auto *strict = new QCheckBox(tr("Refuse to start while it finds a problem (strict, for tests)"));
        strict->setObjectName(QStringLiteral("hwStrict"));
        strict->setChecked(check["strict"].toBool());
        connect(strict, &QCheckBox::clicked, this, [this](bool on) {
            const QByteArray i = id.toUtf8(), s = QJsonDocument(QJsonObject{{"lint", on ? "strict" : "report"}}).toJson(QJsonDocument::Compact);
            async(this, [i, s] { return take(nvm_set_settings_json(i.constData(), s.constData())); }, [this, on](const QJsonObject &r) {
                say(!r["ok"].toBool() ? r["error"].toString()
                    : on ? tr("Strict: a start is refused while the check finds a problem that isn't acknowledged.") : tr("The config check reports, and never stops a start."),
                    !r["ok"].toBool());
                if (hooks.refetch)
                    hooks.refetch();
            });
        });
        foot->addWidget(strict);
        foot->addStretch(1);
        auto *ackSel = button(tr("Acknowledge selected"), "plain");
        ackSel->setObjectName(QStringLiteral("hwAckSelected"));
        ackSel->setEnabled(std::any_of(opened.begin(), opened.end(), [](const QString &s) { return s.startsWith(QStringLiteral("sel:")); }));
        connect(ackSel, &QPushButton::clicked, this, [this] { ackSelected(); });
        foot->addWidget(ackSel);
        l->addLayout(foot);
    }

    // the chosen findings acknowledged, one after the other
    void ackSelected()
    {
        QStringList keys;
        for (const QString &s : std::as_const(opened))
            if (s.startsWith(QStringLiteral("sel:")))
                keys << s.mid(4);
        for (const QString &k : std::as_const(keys))
            opened.remove(QStringLiteral("sel:") + k);
        ackNext(keys);
    }
    void ackNext(QStringList keys)
    {
        if (keys.isEmpty())
            return;
        const QString key = keys.takeFirst();
        runOp(QJsonObject{{"op", "ack"}, {"key", key}}, [this, keys](const QJsonObject &r) {
            if (r["ok"].toBool())
                QTimer::singleShot(0, this, [this, keys] { ackNext(keys); });
        });
    }
};

} // namespace hwk
