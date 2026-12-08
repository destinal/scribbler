// The program's appearance: the desktop's colours ("Follow the system", the default), or a light or a
// dark set of the program's own (Preferences > Appearance; for one run `--appearance light|dark|system`
// or SCRIBBLER_APPEARANCE). A choice takes effect at once in every open window.
//
// Light and Dark set a whole palette - every colour group and role, menus, tool tips and the classes a
// platform theme colours apart included - so that every widget follows, not only this program's own
// colours (shell::look(), told from the palette). Styles that draw with the platform's own colours and
// ignore a palette (Windows' and macOS's, Kvantum) are swapped for Fusion while a set of our own is shown.
// On KDE the set is also given as a colour scheme of the program's own (kdeSchemeFile): Breeze colours
// the menu bar and the top toolbars from a scheme, not from the palette.
//
// Following the system on Linux: Qt reads the desktop's light or dark preference (the desktop portal's
// org.freedesktop.appearance color-scheme) only from 6.5 on, and before that has a dark palette only
// where the theme it loads gives one (KDE's colours). So the portal is asked here as well (with QtDBus,
// where it was found at build time; its change signal is followed), else GTK_THEME ending in ":dark" is
// taken; where the desktop prefers dark and Qt's palette is light (or the other way round), the set of
// our own is shown. Windows and macOS follow the system as Qt does.
//
// Pages built before a change keep colours they were given (style sheets, palettes, items' colours, links
// in labels, one-line labels' colours): those that are one of the program's colours (shell::Look) or the
// palette's are changed over to their counterparts in the new set, in every open window, and text coloured
// by a highlighter is coloured again. What paints itself asks shell::look() as it paints. The printer's
// screen and the terminals stay dark in both; the 3D view's background follows the set.
#pragma once
#include <QtWidgets>
#include <functional>
#include "shell.h"
#include "env.h"
#ifdef SCRIBBLER_DBUS
#include <QtDBus>
#endif

namespace appearance {

enum class Mode { System, Light, Dark };

inline QString modeName(Mode m)
{
    return m == Mode::Light ? QStringLiteral("light") : m == Mode::Dark ? QStringLiteral("dark") : QStringLiteral("system");
}

inline bool parseMode(const QString &text, Mode *m)
{
    const QString t = text.trimmed().toLower();
    if (t == "light")
        *m = Mode::Light;
    else if (t == "dark")
        *m = Mode::Dark;
    else if (t == "system" || t == "auto" || t == "follow")
        *m = Mode::System;
    else
        return false;
    return true;
}

// The program's own sets. Contrast (WCAG): text on window 13:1 (dark) and 14.5:1 (light); disabled text,
// which notes in the dialogs are, 5:1 and 4.5:1; links on a field 8.5:1 and 6.8:1.
inline QPalette ownPalette(bool dark)
{
    struct Set {
        QPalette::ColorRole role;
        QRgb active, disabled;
    };
    const QList<Set> sets = dark ? QList<Set>{
        {QPalette::Window, 0x1f2329, 0x1f2329},       {QPalette::WindowText, 0xe6e9ee, 0x8a919d},
        {QPalette::Base, 0x16191e, 0x1b1e23},         {QPalette::AlternateBase, 0x1c2026, 0x1c2026},
        {QPalette::ToolTipBase, 0x2a303a, 0x2a303a},  {QPalette::ToolTipText, 0xe6e9ee, 0x8a919d},
        {QPalette::PlaceholderText, 0x8b93a1, 0x6c7380},
        {QPalette::Text, 0xe6e9ee, 0x8a919d},         {QPalette::Button, 0x2a2f37, 0x252930},
        {QPalette::ButtonText, 0xe6e9ee, 0x8a919d},   {QPalette::BrightText, 0xff7b72, 0xff7b72},
        {QPalette::Light, 0x3d434d, 0x3d434d},        {QPalette::Midlight, 0x333943, 0x333943},
        {QPalette::Mid, 0x262b32, 0x262b32},          {QPalette::Dark, 0x121418, 0x121418},
        {QPalette::Shadow, 0x08090b, 0x08090b},       {QPalette::Highlight, 0x2f6fd0, 0x3a4049},
        {QPalette::HighlightedText, 0xffffff, 0x9aa3b2}, {QPalette::Link, 0x7db8ff, 0x5b7fae},
        {QPalette::LinkVisited, 0xc39bff, 0x8a74b0},
    } : QList<Set>{
        {QPalette::Window, 0xeef0f3, 0xeef0f3},       {QPalette::WindowText, 0x1b1f26, 0x666e79},
        {QPalette::Base, 0xffffff, 0xf4f5f7},         {QPalette::AlternateBase, 0xf5f6f8, 0xf5f6f8},
        {QPalette::ToolTipBase, 0xffffff, 0xffffff},  {QPalette::ToolTipText, 0x1b1f26, 0x666e79},
        {QPalette::PlaceholderText, 0x6b737e, 0x9aa1ab},
        {QPalette::Text, 0x1b1f26, 0x666e79},         {QPalette::Button, 0xf6f7f9, 0xeceef1},
        {QPalette::ButtonText, 0x1b1f26, 0x666e79},   {QPalette::BrightText, 0xc62828, 0xc62828},
        {QPalette::Light, 0xffffff, 0xffffff},        {QPalette::Midlight, 0xf3f4f6, 0xf3f4f6},
        {QPalette::Mid, 0xc3c8cf, 0xc3c8cf},          {QPalette::Dark, 0x9aa1ab, 0x9aa1ab},
        {QPalette::Shadow, 0x5b6472, 0x5b6472},       {QPalette::Highlight, 0x2f6fd0, 0xc9ced6},
        {QPalette::HighlightedText, 0xffffff, 0x666e79}, {QPalette::Link, 0x1d58b0, 0x7a93bd},
        {QPalette::LinkVisited, 0x6a3fb0, 0x9c86c4},
    };
    QPalette p;
    for (const Set &s : sets) {
        p.setColor(QPalette::Active, s.role, QColor(s.active));
        p.setColor(QPalette::Inactive, s.role, QColor(s.active));
        p.setColor(QPalette::Disabled, s.role, QColor(s.disabled));
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    p.setColor(QPalette::Active, QPalette::Accent, QColor(0x2f6fd0));
    p.setColor(QPalette::Inactive, QPalette::Accent, QColor(0x2f6fd0));
    p.setColor(QPalette::Disabled, QPalette::Accent, p.color(QPalette::Disabled, QPalette::Highlight));
#endif
    return p;
}

// KDE: a colour scheme file of the set (the format of /usr/share/color-schemes), for qApp's
// KDE_COLOR_SCHEME_PATH - KDE's way to give one program a scheme of its own. Breeze paints the menu
// bar and the top toolbars (its "tools area") in the scheme's Header colours, read from that file
// or else from the desktop's scheme, not from the palette: without it they kept the desktop's dark
// (or light) header under scribbler's light (or dark) set. KDE's platform theme also hands the file
// to KWin for the window's title bar. Its own name for each set: Breeze reads a file once per name.
inline QString kdeSchemeFile(bool dark, const QPalette &p)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const QString path = dir + (dark ? "/scribbler-dark.colors" : "/scribbler-light.colors");
    const auto rgb = [](const QColor &c) { return QStringLiteral("%1,%2,%3").arg(c.red()).arg(c.green()).arg(c.blue()); };
    const auto A = QPalette::Active, D = QPalette::Disabled;
    // a set of colours as KColorScheme has them: background, alternate, text and the rest
    const auto group = [&](const char *name, const QColor &back, const QColor &alt, const QColor &text) {
        return QStringLiteral("[Colors:%1]\nBackgroundNormal=%2\nBackgroundAlternate=%3\nForegroundNormal=%4\nForegroundInactive=%5\n"
                              "ForegroundActive=%6\nForegroundLink=%7\nForegroundVisited=%8\nForegroundNegative=%9\n")
                   .arg(QString::fromLatin1(name), rgb(back), rgb(alt), rgb(text), rgb(p.color(D, QPalette::Text)), rgb(p.color(A, QPalette::Highlight)),
                        rgb(p.color(A, QPalette::Link)), rgb(p.color(A, QPalette::LinkVisited)))
               .arg(rgb(p.color(A, QPalette::BrightText)))
               + QStringLiteral("ForegroundNeutral=%1\nForegroundPositive=%2\nDecorationFocus=%3\nDecorationHover=%3\n\n")
                     .arg(dark ? "244,197,115" : "110,73,0", dark ? "127,224,164" : "20,90,52", rgb(p.color(A, QPalette::Highlight)));
    };
    const QColor window = p.color(A, QPalette::Window), text = p.color(A, QPalette::WindowText);
    QString s = QStringLiteral("[General]\nColorScheme=%1\nName=%1\n\n").arg(dark ? "scribbler-dark" : "scribbler-light");
    s += group("Window", window, p.color(A, QPalette::AlternateBase), text);
    s += group("Header", window, p.color(A, QPalette::AlternateBase), text);
    s += group("Header][Inactive", window, p.color(A, QPalette::AlternateBase), text);
    s += group("View", p.color(A, QPalette::Base), p.color(A, QPalette::AlternateBase), p.color(A, QPalette::Text));
    s += group("Button", p.color(A, QPalette::Button), p.color(A, QPalette::Midlight), p.color(A, QPalette::ButtonText));
    s += group("Selection", p.color(A, QPalette::Highlight), p.color(A, QPalette::Highlight), p.color(A, QPalette::HighlightedText));
    s += group("Tooltip", p.color(A, QPalette::ToolTipBase), p.color(A, QPalette::ToolTipBase), p.color(A, QPalette::ToolTipText));
    s += group("Complementary", window, p.color(A, QPalette::AlternateBase), text);
    s += QStringLiteral("[ColorEffects:Disabled]\nColor=56,56,56\nColorAmount=0\nColorEffect=0\nContrastAmount=0.65\nContrastEffect=1\n"
                        "IntensityAmount=0.1\nIntensityEffect=2\n\n[ColorEffects:Inactive]\nEnable=false\n\n");
    s += QStringLiteral("[WM]\nactiveBackground=%1\nactiveBlend=%1\nactiveForeground=%2\ninactiveBackground=%1\ninactiveBlend=%1\ninactiveForeground=%3\n")
             .arg(rgb(window), rgb(text), rgb(p.color(D, QPalette::WindowText)));
    QFile f(path);
    if (f.open(QIODevice::ReadOnly) && f.readAll() == s.toUtf8())
        return path;
    f.close();
    if (!QDir().mkpath(dir) || !f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(s.toUtf8()) < 0)
        return QString();
    return path;
}

// The classes a platform theme can colour apart from the rest (QApplicationPrivate::initializeWidgetPalettesFromTheme)
inline QList<QByteArray> themedClasses()
{
    return {"QToolButton", "QAbstractButton", "QCheckBox", "QRadioButton", "QHeaderView", "QAbstractItemView", "QMessageBoxLabel",
            "QTabBar", "QLabel", "QGroupBox", "QMenu", "QMenuBar", "QTextEdit", "QTextControl", "QLineEdit"};
}

// A colour of the old set -> its counterpart in the new: the program's own colours (and those blended
// from them in style sheets), then the palette's. (A white or black that is not one of them is written
// by name - "white" - where it is in a style sheet: the text on the blue button.)
class Recolour
{
public:
    Recolour(const shell::Look &a, const shell::Look &b, const QPalette &pa, const QPalette &pb)
    {
        using shell::blend;
        const auto pair = [this](const QColor &x, const QColor &y) {
            const QRgb k = x.rgb() & 0xffffff;
            if (map.contains(k))
                return;
            map.insert(k, y);
        };
        const QList<QColor shell::Look::*> fields = {
            &shell::Look::window, &shell::Look::side, &shell::Look::card, &shell::Look::line, &shell::Look::text,
            &shell::Look::soft, &shell::Look::softer, &shell::Look::accent, &shell::Look::accentOver, &shell::Look::link,
            &shell::Look::mark, &shell::Look::picked, &shell::Look::over, &shell::Look::okBack, &shell::Look::okText,
            &shell::Look::waitBack, &shell::Look::waitText, &shell::Look::offBack, &shell::Look::offText, &shell::Look::noteBack,
            &shell::Look::noteLine, &shell::Look::noteTitle, &shell::Look::noteText, &shell::Look::dotOn, &shell::Look::dotWait,
            &shell::Look::dotOff};
        for (const auto f : fields)
            pair(a.*f, b.*f);
        pair(blend(a.line, a.text, 0.25), blend(b.line, b.text, 0.25));
        pair(blend(a.line, a.text, 0.35), blend(b.line, b.text, 0.35));
        pair(blend(a.side, a.text, 0.22), blend(b.side, b.text, 0.22));
        pair(blend(a.side, a.text, 0.38), blend(b.side, b.text, 0.38));
        pair(blend(a.card, a.text, 0.22), blend(b.card, b.text, 0.22));
        pair(blend(a.card, a.text, 0.38), blend(b.card, b.text, 0.38));
        pair(blend(a.card, a.line, 0.7), blend(b.card, b.line, 0.7));
        pair(blend(a.okBack, a.okText, 0.3), blend(b.okBack, b.okText, 0.3));
        pair(blend(a.window, a.text, 0.16), blend(b.window, b.text, 0.16));
        for (int g : {int(QPalette::Active), int(QPalette::Disabled)})
            for (int r = 0; r < QPalette::NColorRoles; ++r)
                pair(pa.color(QPalette::ColorGroup(g), QPalette::ColorRole(r)), pb.color(QPalette::ColorGroup(g), QPalette::ColorRole(r)));
    }

    // every open window, from the top down (a page's own colours first, then what it holds)
    void apply() const
    {
        if (map.isEmpty())
            return;
        for (QWidget *w : QApplication::topLevelWidgets())
            widget(w);
    }

private:
    QHash<QRgb, QColor> map;

    bool find(const QColor &c, QColor *to) const
    {
        const auto it = map.constFind(c.rgb() & 0xffffff);
        if (it == map.cend())
            return false;
        *to = QColor(it->red(), it->green(), it->blue(), c.alpha());
        return true;
    }

    // "#rrggbb" in a style sheet or a label's rich text
    QString text(const QString &s, bool *changed) const
    {
        static const QRegularExpression hex(QStringLiteral("#[0-9a-fA-F]{6}(?![0-9a-fA-F])"));
        QString out;
        qsizetype at = 0;
        auto it = hex.globalMatch(s);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            QColor to;
            out += s.mid(at, m.capturedStart() - at);
            if (find(QColor(m.captured()), &to)) {
                out += to.name();
                *changed = true;
            } else {
                out += m.captured();
            }
            at = m.capturedEnd();
        }
        return out + s.mid(at);
    }

    void brushes(QTreeWidgetItem *it, int columns) const
    {
        for (int c = 0; c < columns; ++c)
            for (int role : {int(Qt::ForegroundRole), int(Qt::BackgroundRole)}) {
                const QVariant v = it->data(c, role);
                QColor to;
                if (v.canConvert<QBrush>() && v.userType() != QMetaType::UnknownType && find(qvariant_cast<QBrush>(v).color(), &to))
                    it->setData(c, role, QBrush(to));
            }
    }

    void widget(QWidget *w) const
    {
        bool changed = false;
        const QString sheet = w->styleSheet();
        if (!sheet.isEmpty()) {
            const QString s = text(sheet, &changed);
            if (changed)
                w->setStyleSheet(s);
        }
        if (w->testAttribute(Qt::WA_SetPalette)) {
            // only the colours given to this widget: those it has as its parent has them are inherited
            const QPalette above = w->parentWidget() ? w->parentWidget()->palette() : QApplication::palette(w);
            QPalette p = w->palette();
            bool any = false;
            for (int g : {int(QPalette::Active), int(QPalette::Inactive), int(QPalette::Disabled)})
                for (int r = 0; r < QPalette::NColorRoles; ++r) {
                    const auto grp = QPalette::ColorGroup(g);
                    const auto role = QPalette::ColorRole(r);
                    const QColor c = p.color(grp, role);
                    QColor to;
                    if (c.rgba() != above.color(grp, role).rgba() && find(c, &to)) {
                        p.setColor(grp, role, to);
                        any = true;
                    }
                }
            if (any)
                w->setPalette(p);
        }
        if (auto *line = dynamic_cast<shell::OneLine *>(w)) {
            QColor to;
            if (line->colour().isValid() && find(line->colour(), &to))
                line->setColor(to);
        }
        if (auto *label = qobject_cast<QLabel *>(w)) {
            bool rich = false;
            const QString t = label->text();
            if (t.contains('#') && Qt::mightBeRichText(t)) {
                const QString s = text(t, &rich);
                if (rich)
                    label->setText(s);
            }
        }
        // text coloured by a highlighter (the log's lines): coloured again, now with the new set's colours
        QTextDocument *doc = nullptr;
        if (auto *plain = qobject_cast<QPlainTextEdit *>(w))
            doc = plain->document();
        else if (auto *rich = qobject_cast<QTextEdit *>(w))
            doc = rich->document();
        if (doc)
            for (QSyntaxHighlighter *h : doc->findChildren<QSyntaxHighlighter *>())
                h->rehighlight();
        if (auto *tree = qobject_cast<QTreeWidget *>(w)) {
            for (QTreeWidgetItemIterator it(tree); *it; ++it)
                brushes(*it, tree->columnCount());
        } else if (auto *list = qobject_cast<QListWidget *>(w)) {
            for (int i = 0; i < list->count(); ++i) {
                QListWidgetItem *it = list->item(i);
                QColor to;
                if (it->data(Qt::ForegroundRole).isValid() && find(it->foreground().color(), &to))
                    it->setForeground(to);
                if (it->data(Qt::BackgroundRole).isValid() && find(it->background().color(), &to))
                    it->setBackground(to);
            }
        }
        for (QObject *o : w->children())
            if (o->isWidgetType())
                widget(static_cast<QWidget *>(o));
    }
};

// The one that decides and applies the appearance (one per program: Controller::get())
class Controller : public QObject
{
public:
    static Controller *get()
    {
        static Controller *one = new Controller(qApp);
        return one;
    }

    // At the start, before any window: the kept choice, unless the command line (--appearance, taken out
    // of `args`) or SCRIBBLER_APPEARANCE says otherwise for this run.
    void start(QStringList *args)
    {
        trace = envSet("APPEARANCE_TRACE");
        originalStyle = QApplication::style()->name();
        Mode m = Mode::System;
        parseMode(QSettings().value("preferences/appearance", "system").toString(), &m);
        kept = m;
        if (envSet("APPEARANCE")) {
            if (parseMode(envValue("APPEARANCE"), &m))
                oneOff = QStringLiteral("SCRIBBLER_APPEARANCE");
            else
                fprintf(stderr, "scribbler: SCRIBBLER_APPEARANCE=%s: not light, dark or system; left as it is kept\n", qPrintable(envValue("APPEARANCE")));
        }
        for (int i = 1; i < args->size(); ++i) {
            const QString a = args->at(i);
            QString v;
            if (a == "--appearance" && i + 1 < args->size()) {
                v = args->at(i + 1);
                args->remove(i, 2);
            } else if (a.startsWith("--appearance=")) {
                v = a.mid(13);
                args->remove(i, 1);
            } else {
                continue;
            }
            --i;
            if (parseMode(v, &m))
                oneOff = QStringLiteral("--appearance");
            else
                fprintf(stderr, "scribbler: --appearance %s: not light, dark or system; left as it is kept\n", qPrintable(v));
        }
        now = m;
        qApp->installEventFilter(this);
        later = new QTimer(this);
        later->setSingleShot(true);
        later->setInterval(150);
        connect(later, &QTimer::timeout, this, [this] { apply(); });
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, later, [this] { later->start(); });
#endif
#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
        askPortal();
#endif
        apply();
    }

    Mode mode() const { return now; }
    Mode keptMode() const { return kept; }
    QString oneOffSource() const { return oneOff; }      // what set this run's appearance ("" when it is the kept choice)

    // Preferences: kept, and in effect at once (replacing a choice for this run)
    void choose(Mode m)
    {
        QSettings().setValue("preferences/appearance", modeName(m));
        kept = m;
        oneOff.clear();
        if (m != now) {
            now = m;
            apply();
        }
    }

    // for this run only, not kept (SCRIBBLER_APPEARANCE_PLAY, for pictures of a change while windows are open)
    void setForRun(Mode m, const QString &source)
    {
        oneOff = source;
        now = m;
        apply();
    }

    // what is shown now, in words (for the Preferences dialog)
    QString shownNow() const
    {
        if (now != Mode::System)
            return ownShown ? (ownDark ? tr("scribbler's dark colours") : tr("scribbler's light colours")) : QString();
        if (ownShown)
            return ownDark ? tr("the desktop prefers dark (%1): scribbler's dark colours").arg(said)
                           : tr("the desktop prefers light (%1): scribbler's light colours").arg(said);
        return said.isEmpty() ? tr("the desktop's colours") : tr("the desktop's colours (%1)").arg(said);
    }

    std::function<void()> onApplied;        // (the Preferences dialog, to say what is shown)

protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        // the system's colours changed (a theme switched while the program runs): in "Follow the system" decided again
        if (o == qApp && e->type() == QEvent::ApplicationPaletteChange && !busy && now == Mode::System)
            later->start();
        return QObject::eventFilter(o, e);
    }

private:
    explicit Controller(QObject *parent) : QObject(parent) {}

    static QString tr(const char *s) { return QCoreApplication::translate("Appearance", s); }

    // the desktop's preference: 1 dark, 0 light, -1 not known; `said` where it came from
    int prefersDark()
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const Qt::ColorScheme s = QGuiApplication::styleHints()->colorScheme();
        if (s != Qt::ColorScheme::Unknown) {
            said = tr("as reported by Qt");
            return s == Qt::ColorScheme::Dark ? 1 : 0;
        }
#endif
        if (portal == 1 || portal == 2) {
            said = tr("the desktop portal's colour scheme");
            return portal == 1 ? 1 : 0;
        }
        const QString gtk = qEnvironmentVariable("GTK_THEME");
        if (gtk.endsWith(QLatin1String(":dark"), Qt::CaseInsensitive)) {
            said = QStringLiteral("GTK_THEME=%1").arg(gtk);
            return 1;
        }
        said.clear();
        return -1;
    }

#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    // org.freedesktop.portal.Settings: Read("org.freedesktop.appearance", "color-scheme") -> 0 no preference,
    // 1 prefer dark, 2 prefer light; and its SettingChanged signal for that key (then asked again)
    void askPortal()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            return;
        const QString service = QStringLiteral("org.freedesktop.portal.Desktop"), path = QStringLiteral("/org/freedesktop/portal/desktop"),
                      iface = QStringLiteral("org.freedesktop.portal.Settings");
        if (!watching) {
            watching = true;
            changed = new QTimer(this);
            changed->setSingleShot(true);
            changed->setInterval(50);
            connect(changed, &QTimer::timeout, this, [this] { askPortal(); });
            bus.connect(service, path, iface, QStringLiteral("SettingChanged"),
                        {QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme")}, QString(), changed, SLOT(start()));
        }
        QDBusMessage m = QDBusMessage::createMethodCall(service, path, iface, QStringLiteral("Read"));
        m << QStringLiteral("org.freedesktop.appearance") << QStringLiteral("color-scheme");
        auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m, 3000), this);
        connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *call) {
            call->deleteLater();
            const QDBusMessage r = call->reply();
            int v = -1;
            if (r.type() == QDBusMessage::ReplyMessage && !r.arguments().isEmpty()) {
                QVariant x = r.arguments().first();
                while (x.userType() == qMetaTypeId<QDBusVariant>())     // (Read answers a variant in a variant)
                    x = qvariant_cast<QDBusVariant>(x).variant();
                bool ok = false;
                v = int(x.toUInt(&ok));
                if (!ok)
                    v = -1;
            }
            if (trace)
                fprintf(stderr, "appearance: portal color-scheme %d%s\n", v, r.type() == QDBusMessage::ErrorMessage ? qPrintable(" (" + r.errorName() + ")") : "");
            if (v != portal) {
                portal = v;
                if (now == Mode::System)
                    apply();
            }
        });
    }
#endif

    static bool styleIgnoresPalette(const QString &name)
    {
        const QString n = name.toLower();
        return n == "windowsvista" || n == "windows11" || n == "macos" || n == "macintosh" || n.startsWith("kvantum");
    }

    void showSystem()
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0) && (defined(Q_OS_WIN) || defined(Q_OS_MACOS))
        if (schemeAsked) {
            QGuiApplication::styleHints()->unsetColorScheme();
            schemeAsked = false;
        }
#endif
        if (QApplication::style()->name().compare(originalStyle, Qt::CaseInsensitive) != 0)
            if (QStyle *s = QStyleFactory::create(originalStyle))
                QApplication::setStyle(s);
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
        if (kdeScheme) {        // (before the palette: Breeze and KDE's theme read it when the palette changes)
            qApp->setProperty("KDE_COLOR_SCHEME_PATH", QVariant());
            kdeScheme = false;
        }
#endif
        QApplication::setPalette(QPalette());       // (no colour of its own: all the theme's)
        for (auto it = classesKept.cbegin(); it != classesKept.cend(); ++it)
            QApplication::setPalette(it.value(), it.key().constData());
        // (no palette of the theme's for them: the system's, as the rest - set again at each change of the system's)
        for (const QByteArray &c : forcedClasses)
            QApplication::setPalette(QApplication::palette(), c.constData());
        classesKept.clear();
        if (tipKept) {
            QToolTip::setPalette(tipPalette);
            tipKept = false;
        }
        ownShown = false;
    }

    void showOwn(bool dark)
    {
        if (!ownShown) {
            // what the theme gave classes of widgets apart from the rest, and tool tips: kept to give back
            const QPalette app = QApplication::palette();
            for (const QByteArray &c : themedClasses()) {
                const QPalette p = QApplication::palette(c.constData());
                if (p != app)
                    classesKept.insert(c, p);
            }
            tipPalette = QToolTip::palette();
            tipKept = true;
        }
        if (styleIgnoresPalette(QApplication::style()->name()))
            QApplication::setStyle(QStringLiteral("Fusion"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0) && (defined(Q_OS_WIN) || defined(Q_OS_MACOS))
        // (the windows' frames and the system's own dialogs: as asked, where Qt can ask the system)
        QGuiApplication::styleHints()->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
        schemeAsked = true;
#endif
        const QPalette p = ownPalette(dark);
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
        // KDE (Breeze's menu bar and top toolbars, KWin's title bar): the set as a colour scheme of this program's own
        if (QApplication::style()->name().startsWith(QLatin1String("breeze"), Qt::CaseInsensitive)
            || qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QLatin1String("KDE"), Qt::CaseInsensitive)) {
            const QString file = kdeSchemeFile(dark, p);
            if (!file.isEmpty()) {
                qApp->setProperty("KDE_COLOR_SCHEME_PATH", file);
                kdeScheme = true;
            }
        }
#endif
        QApplication::setPalette(p);
        for (auto it = classesKept.cbegin(); it != classesKept.cend(); ++it)
            QApplication::setPalette(p, it.key().constData());
        // Fusion draws a tick box's and a round button's edge in the window's colour made darker: on a dark window
        // that edge is lost. Those two get a lighter "window" (which they only draw that edge with).
        QPalette boxes = p;
        if (dark)
            for (int g : {int(QPalette::Active), int(QPalette::Inactive), int(QPalette::Disabled)})
                boxes.setColor(QPalette::ColorGroup(g), QPalette::Window, QColor(g == QPalette::Disabled ? 0x4d535d : 0x737b88));
        for (const char *c : {"QCheckBox", "QRadioButton"}) {
            if (!classesKept.contains(c))
                forcedClasses.insert(c);
            QApplication::setPalette(boxes, c);
        }
        QToolTip::setPalette(p);
        ownShown = true;
        ownDark = dark;
    }

    void apply()
    {
        const shell::Look before = shell::look();
        const QPalette paletteBefore = QApplication::palette();
        busy = true;
        if (now == Mode::Light || now == Mode::Dark) {
            showOwn(now == Mode::Dark);
            said.clear();
        } else {
            showSystem();
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
            // Linux and the like: where the desktop prefers the other kind than Qt's palette is, ours of that kind
            const bool paletteDark = QApplication::palette().color(QPalette::Window).lightness() < 128;
            const int want = prefersDark();
            if (want >= 0 && (want == 1) != paletteDark)
                showOwn(want == 1);
#endif
        }
        busy = false;
        const shell::Look after = shell::look();
        if (trace)
            fprintf(stderr, "appearance: %s -> %s, style %s, window %s\n", qPrintable(modeName(now)), qPrintable(shownNow()),
                    qPrintable(QApplication::style()->name()), qPrintable(after.window.name()));
        if (before.window != after.window || before.text != after.text)
            Recolour(before, after, paletteBefore, QApplication::palette()).apply();
        if (onApplied)
            onApplied();
    }

    Mode now = Mode::System, kept = Mode::System;
    QString oneOff, said, originalStyle;
    bool busy = false, ownShown = false, ownDark = false, trace = false;
    QTimer *later = nullptr;
    QHash<QByteArray, QPalette> classesKept;
    QSet<QByteArray> forcedClasses;
    QPalette tipPalette;
    bool tipKept = false;
    bool kdeScheme = false;     // KDE_COLOR_SCHEME_PATH set to a set of ours (kdeSchemeFile)
    int portal = -1;        // the portal's color-scheme (-1: not asked or no answer)
#if defined(SCRIBBLER_DBUS) && defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    bool watching = false;
    QTimer *changed = nullptr;
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0) && (defined(Q_OS_WIN) || defined(Q_OS_MACOS))
    bool schemeAsked = false;
#endif
};

}   // namespace appearance
