#include "include/ui/utils/ProcessIcon.h"

#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QIconEngine>
#include <QPainter>

#include <algorithm>
#include <utility>

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include <array>
#endif

#ifdef Q_OS_WIN
#include "include/sys/windows/guihelper.h"
#elif defined(Q_OS_MACOS)
#include <QFileIconProvider>
#else
#include "include/ui/setting/ThemeManager.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QPalette>
#include <QPen>
#include <QPixmapCache>
#include <QPolygonF>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QTextStream>
#endif

namespace {
#ifdef Q_OS_MACOS
    // Never destroyed: icons must not outlive the application object at exit.
    QFileIconProvider &processIconProvider() {
        static auto *provider = new QFileIconProvider;
        return *provider;
    }
#endif

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    class CachedFileIconEngine;

    // Never destroyed, like the cached icons that own the engines.
    QList<CachedFileIconEngine *> &cachedFileIconEngines() {
        static auto *engines = new QList<CachedFileIconEngine *>;
        return *engines;
    }

    // Reads the image from the program's file on Windows. Qt's macOS file icons before 6.11 ask the system on every paint.
    class CachedFileIconEngine final : public QIconEngine {
    public:
#ifdef Q_OS_WIN
        using Source = QString;
#else
        using Source = QIcon;
#endif

        explicit CachedFileIconEngine(Source from) : source(std::move(from)) { cachedFileIconEngines() << this; }

        ~CachedFileIconEngine() override { cachedFileIconEngines().removeOne(this); }

        void paint(QPainter *painter, const QRect &rect, QIcon::Mode, QIcon::State) override {
            const qreal scale = painter->device() != nullptr ? painter->device()->devicePixelRatio() : qApp->devicePixelRatio();
            painter->drawPixmap(rect, devicePixmap((QSizeF(rect.size()) * scale).toSize()));
        }

        QPixmap pixmap(const QSize &size, QIcon::Mode, QIcon::State) override { return devicePixmap(size); }

        QPixmap scaledPixmap(const QSize &size, QIcon::Mode, QIcon::State, qreal scale) override {
            // Logical pixels since Qt 6.8, device pixels before.
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
            return devicePixmap((QSizeF(size) * scale).toSize());
#else
            Q_UNUSED(scale)
            return devicePixmap(size);
#endif
        }

#ifndef Q_OS_WIN
        // Forwarded without a lookup: completers size every row through these.
        QSize actualSize(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
            return source.actualSize(size, mode, state);
        }

        QList<QSize> availableSizes(QIcon::Mode mode, QIcon::State state) override { return source.availableSizes(mode, state); }

        bool isNull() override { return source.isNull(); }
#endif

        QString key() const override { return QStringLiteral("CachedFileIconEngine"); }

        QIconEngine *clone() const override { return new CachedFileIconEngine(source); }

        void dropPixmaps() { recent = {}; }

    private:
        QPixmap devicePixmap(const QSize &size) {
            for (const auto &[recentSize, recentPixmap] : recent) {
                if (recentSize == size && !recentPixmap.isNull()) return recentPixmap;
            }
#ifdef Q_OS_WIN
            QPixmap fresh = Windows_ProgramPixmap(source, std::min(size.width(), size.height()));
#else
            QPixmap fresh = source.pixmap(size, 1.0);
#endif
            // Null when the system gave up on the lookup; the next paint asks again.
            if (!fresh.isNull()) {
                recent[1] = std::move(recent[0]);
                recent[0] = {size, fresh};
            }
            return fresh;
        }

        Source source;
        std::array<std::pair<QSize, QPixmap>, 2> recent;
    };

#ifdef Q_OS_MACOS
    QIcon withCachedPixmaps(QIcon icon) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 11, 0)
        return icon;
#else
        if (icon.isNull()) return icon;
        return QIcon(new CachedFileIconEngine(std::move(icon)));
#endif
    }
#endif
#else
    // Built-in vector fallback for Linux CLI programs and executables without a desktop icon:
    // stays sharp at any HiDPI scale and follows the active theme instead of relying on 16px PNG theme icons.
    class GenericProgramIconEngine final : public QIconEngine {
    public:
        void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override {
            Q_UNUSED(state)
            if (rect.isEmpty()) return;
            const qreal side = std::min(rect.width(), rect.height());
            const QPointF origin(rect.x() + (rect.width() - side) / 2.0, rect.y() + (rect.height() - side) / 2.0);
            const QColor ink = tint(mode);
            const qreal u = side / 16.0;

            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            painter->translate(origin);

            const QRectF frame(1.75 * u, 2.25 * u, 12.5 * u, 11.5 * u);
            QColor fill = ink;
            fill.setAlphaF(0.08f);
            painter->setBrush(fill);
            QColor border = ink;
            border.setAlphaF(0.85f);
            painter->setPen(QPen(border, 1.33 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawRoundedRect(frame, 2.5 * u, 2.5 * u);

            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(ink, 1.33 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPolyline(QPolygonF{{4.75 * u, 6.1 * u}, {7.05 * u, 8.0 * u}, {4.75 * u, 9.9 * u}});
            painter->drawLine(QPointF(8.6 * u, 9.9 * u), QPointF(11.25 * u, 9.9 * u));
            painter->restore();
        }

        QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
            return scaledPixmap(size, mode, state, 1.0);
        }

        QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
            if (size.isEmpty()) return {};
            const qreal dpr = scale > 0 ? scale : 1.0;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
            const QSize logical = size;
            const QSize pixels = (QSizeF(size) * dpr).toSize();
#else
            const QSize logical = (QSizeF(size) / dpr).toSize();
            const QSize pixels = size;
#endif
            if (pixels.isEmpty()) return {};
            const QColor ink = tint(mode);
            const QString key = QStringLiteral("generic-program-icon/%1x%2/%3/%4")
                                    .arg(pixels.width())
                                    .arg(pixels.height())
                                    .arg(dpr)
                                    .arg(ink.rgba());
            QPixmap cached;
            if (QPixmapCache::find(key, &cached)) return cached;

            QPixmap pm(pixels);
            pm.setDevicePixelRatio(dpr);
            pm.fill(Qt::transparent);
            QPainter painter(&pm);
            paint(&painter, QRect(QPoint(0, 0), logical), mode, state);
            painter.end();
            QPixmapCache::insert(key, pm);
            return pm;
        }

        QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override { return size; }

        QList<QSize> availableSizes(QIcon::Mode, QIcon::State) override {
            return {{16, 16}, {24, 24}, {32, 32}, {48, 48}};
        }

        bool isNull() override { return false; }

        QString key() const override { return QStringLiteral("GenericProgramIconEngine"); }

        QIconEngine *clone() const override { return new GenericProgramIconEngine; }

    private:
        static QColor tint(QIcon::Mode mode) {
            const QPalette palette = QGuiApplication::palette();
            if (mode == QIcon::Disabled) return palette.color(QPalette::Disabled, QPalette::Text);
            if (const auto *look = themeManager()->look()) return look->softInk;
            if (mode == QIcon::Selected && !themeManager()->softTableSelection()) {
                return palette.color(QPalette::Active, QPalette::HighlightedText);
            }
            return palette.color(QPalette::Active, QPalette::Text);
        }
    };

    // Tokenizes a Freedesktop Exec= line, honouring quotes and backslash escapes.
    QStringList splitExecTokens(const QString &value) {
        QStringList tokens;
        QString current;
        bool inToken = false;
        QChar quote;
        for (qsizetype i = 0; i < value.size(); ++i) {
            const QChar ch = value[i];
            if (!quote.isNull()) {
                if (ch == quote) {
                    quote = {};
                } else if (quote == QLatin1Char('"') && ch == QLatin1Char('\\') && i + 1 < value.size()) {
                    current.append(value[++i]);
                } else {
                    current.append(ch);
                }
                continue;
            }
            if (ch.isSpace()) {
                if (inToken) {
                    tokens.append(current);
                    current.clear();
                    inToken = false;
                }
                continue;
            }
            inToken = true;
            if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
                quote = ch;
            } else if (ch == QLatin1Char('\\') && i + 1 < value.size()) {
                current.append(value[++i]);
            } else {
                current.append(ch);
            }
        }
        if (inToken) tokens.append(current);
        return tokens;
    }

    bool isEnvAssignment(const QString &token) {
        const qsizetype eq = token.indexOf(QLatin1Char('='));
        if (eq <= 0) return false;
        for (qsizetype i = 0; i < eq; ++i) {
            const QChar c = token[i];
            if (!(c.isLetterOrNumber() || c == QLatin1Char('_'))) return false;
        }
        return !token[0].isDigit();
    }

    bool isGenericLauncher(const QString &nameLower) {
        static const QSet<QString> launchers{
            QStringLiteral("sh"),     QStringLiteral("bash"),     QStringLiteral("dash"),
            QStringLiteral("zsh"),    QStringLiteral("fish"),     QStringLiteral("env"),
            QStringLiteral("sudo"),   QStringLiteral("su"),       QStringLiteral("pkexec"),
            QStringLiteral("gio"),    QStringLiteral("xdg-open"), QStringLiteral("flatpak"),
            QStringLiteral("snap"),   QStringLiteral("python"),   QStringLiteral("python3"),
            QStringLiteral("perl"),   QStringLiteral("ruby"),     QStringLiteral("node"),
            QStringLiteral("java"),
        };
        return launchers.contains(nameLower);
    }

    bool isBrowserCommand(const QString &cmdLower) {
        for (const QString &token : {
                 QStringLiteral("chrome"),
                 QStringLiteral("chromium"),
                 QStringLiteral("brave"),
                 QStringLiteral("edge"),
                 QStringLiteral("vivaldi"),
                 QStringLiteral("opera"),
             }) {
            if (cmdLower.contains(token)) return true;
        }
        return false;
    }

    bool isWebAppEntry(const QString &execCmd, const QStringList &execTokens, const QString &wmClass) {
        if (wmClass.startsWith(QStringLiteral("crx_"), Qt::CaseInsensitive)
            || wmClass.startsWith(QStringLiteral("chrome-"), Qt::CaseInsensitive)) {
            return true;
        }
        if (!isBrowserCommand(QFileInfo(execCmd).fileName().toLower())) return false;
        for (qsizetype i = 1; i < execTokens.size(); ++i) {
            const QString &arg = execTokens[i];
            if (arg.startsWith(QStringLiteral("--app-id=")) || arg.startsWith(QStringLiteral("--app="))) return true;
        }
        return false;
    }

    bool isGenericWmTail(const QString &tailLower) {
        static const QSet<QString> generic{
            QStringLiteral("desktop"), QStringLiteral("app"),     QStringLiteral("client"),
            QStringLiteral("main"),    QStringLiteral("bin"),     QStringLiteral("gui"),
            QStringLiteral("window"),  QStringLiteral("browser"), QStringLiteral("terminal"),
            QStringLiteral("editor"),  QStringLiteral("viewer"),  QStringLiteral("player"),
            QStringLiteral("launcher"),
        };
        return generic.contains(tailLower);
    }

    QString extractExecCommand(const QStringList &tokens) {
        qsizetype i = 0;
        while (i < tokens.size()) {
            const QString &tok = tokens[i];
            if (isEnvAssignment(tok)) {
                ++i;
                continue;
            }
            const QString base = QFileInfo(tok).fileName();
            if (base == QLatin1String("env")) {
                ++i;
                while (i < tokens.size()) {
                    const QString &opt = tokens[i];
                    if (isEnvAssignment(opt)) {
                        ++i;
                    } else if (opt == QLatin1String("-u") || opt == QLatin1String("--unset")) {
                        i += 2;
                    } else if (opt.startsWith(QLatin1Char('-'))) {
                        ++i;
                    } else {
                        break;
                    }
                }
                continue;
            }
            return tok;
        }
        return {};
    }

    bool isSharedDirectory(const QString &dir) {
        if (dir.isEmpty() || dir == QLatin1String("/")) return true;
        static const QString home = QDir::cleanPath(QDir::homePath());
        static const QSet<QString> shared{
            QStringLiteral("/"),
            QStringLiteral("/bin"),
            QStringLiteral("/sbin"),
            QStringLiteral("/usr"),
            QStringLiteral("/usr/bin"),
            QStringLiteral("/usr/sbin"),
            QStringLiteral("/usr/local"),
            QStringLiteral("/usr/local/bin"),
            QStringLiteral("/usr/local/sbin"),
            QStringLiteral("/usr/share"),
            QStringLiteral("/usr/lib"),
            QStringLiteral("/usr/lib64"),
            QStringLiteral("/usr/libexec"),
            QStringLiteral("/lib"),
            QStringLiteral("/lib64"),
            QStringLiteral("/opt"),
            QStringLiteral("/var"),
            QStringLiteral("/tmp"),
            QStringLiteral("/home"),
            home,
            home + QStringLiteral("/bin"),
            home + QStringLiteral("/.local"),
            home + QStringLiteral("/.local/bin"),
            home + QStringLiteral("/.local/share"),
        };
        return shared.contains(QDir::cleanPath(dir));
    }

    QString expandShellVars(QString value, const QHash<QString, QString> &vars) {
        for (auto it = vars.cbegin(); it != vars.cend(); ++it) {
            value.replace(QStringLiteral("${") + it.key() + QLatin1Char('}'), it.value());
            value.replace(QLatin1Char('$') + it.key(), it.value());
        }
        return value;
    }

    // Follows small #!/bin/sh launcher scripts (e.g. /usr/bin/google-chrome-stable -> /opt/google/chrome/chrome).
    QString nextWrapperTarget(const QString &scriptPath) {
        QFile file(scriptPath);
        if (!file.exists() || file.size() <= 2 || file.size() > 8192 || !file.open(QIODevice::ReadOnly)) return {};
        const QByteArray raw = file.readAll();
        if (!raw.startsWith("#!")) return {};

        const QString scriptDir = QFileInfo(scriptPath).absolutePath();
        QHash<QString, QString> vars;
        vars.insert(QStringLiteral("HERE"), scriptDir);

        QString execCandidate;
        QString lastCommandCandidate;
        const QList<QByteArray> lines = raw.split('\n');
        for (const QByteArray &rawLine : lines) {
            const QString line = QString::fromUtf8(rawLine).trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;

            // Simple VAR=/abs/path or VAR="$(dirname ...)" assignments.
            if (const qsizetype eq = line.indexOf(QLatin1Char('=')); eq > 0) {
                const QString lhs = line.left(eq);
                const bool validVar = !lhs[0].isDigit()
                    && std::all_of(lhs.cbegin(), lhs.cend(), [](QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); });
                if (validVar) {
                    QString rhs = line.mid(eq + 1).trimmed();
                    if (rhs.contains(QStringLiteral("dirname")) && rhs.contains(QStringLiteral("$0"))) {
                        vars.insert(lhs, scriptDir);
                    } else {
                        if (rhs.size() >= 2 && ((rhs.startsWith(QLatin1Char('"')) && rhs.endsWith(QLatin1Char('"')))
                                                || (rhs.startsWith(QLatin1Char('\'')) && rhs.endsWith(QLatin1Char('\''))))) {
                            rhs = rhs.mid(1, rhs.size() - 2);
                        }
                        rhs = expandShellVars(rhs, vars);
                        if (rhs.startsWith(QLatin1Char('/')) && !rhs.contains(QLatin1Char('$'))) {
                            vars.insert(lhs, QDir::cleanPath(rhs));
                        }
                    }
                    continue;
                }
            }

            const QStringList tokens = splitExecTokens(line);
            if (tokens.isEmpty()) continue;

            if (tokens[0] == QLatin1String("exec")) {
                if (tokens.size() < 2) continue;
                // Skip pure fd redirections like `exec < /dev/null` or `exec 2> ...`.
                if (tokens[1].startsWith(QLatin1Char('<')) || tokens[1].startsWith(QLatin1Char('>'))
                    || (tokens[1][0].isDigit() && (tokens[1].contains(QLatin1Char('>')) || tokens[1].contains(QLatin1Char('<'))))) {
                    continue;
                }
                qsizetype idx = 1;
                while (idx < tokens.size()) {
                    if (tokens[idx] == QLatin1String("-a")) idx += 2;
                    else if (tokens[idx] == QLatin1String("-l") || tokens[idx] == QLatin1String("-c")) ++idx;
                    else break;
                }
                if (idx < tokens.size()) {
                    const QString expanded = expandShellVars(tokens[idx], vars);
                    if (expanded.startsWith(QLatin1Char('/')) && !expanded.contains(QLatin1Char('$'))) {
                        execCandidate = QDir::cleanPath(expanded);
                    }
                }
            } else {
                const QString expanded = expandShellVars(tokens[0], vars);
                if (expanded.startsWith(QLatin1Char('/')) && !expanded.contains(QLatin1Char('$'))) {
                    lastCommandCandidate = QDir::cleanPath(expanded);
                }
            }
        }

        const QString target = !execCandidate.isEmpty() ? execCandidate : lastCommandCandidate;
        if (target.isEmpty() || target == scriptPath || !QFileInfo::exists(target)) return {};
        return target;
    }

    QStringList resolveCommandTargets(const QString &cmd) {
        if (cmd.isEmpty()) return {};
        QString resolved;
        if (cmd.startsWith(QStringLiteral("~/"))) {
            resolved = QDir::homePath() + cmd.mid(1);
        } else if (cmd.contains(QLatin1Char('/'))) {
            resolved = QDir::cleanPath(cmd);
        } else {
            resolved = QStandardPaths::findExecutable(cmd);
        }
        if (resolved.isEmpty() || !QFileInfo::exists(resolved)) return {};

        QStringList targets;
        const auto addPath = [&](const QString &p) {
            if (p.isEmpty()) return;
            const QString cleaned = QDir::cleanPath(p);
            if (!targets.contains(cleaned)) targets.append(cleaned);
            const QString canonical = QFileInfo(cleaned).canonicalFilePath();
            if (!canonical.isEmpty() && !targets.contains(canonical)) targets.append(canonical);
        };

        QString current = resolved;
        for (int depth = 0; depth < 3; ++depth) {
            addPath(current);
            const QString canonical = QFileInfo(current).canonicalFilePath();
            const QString next = nextWrapperTarget(!canonical.isEmpty() ? canonical : current);
            if (next.isEmpty() || targets.contains(next)) break;
            current = next;
        }
        return targets;
    }

    QIcon loadDesktopIcon(const QString &iconValue) {
        if (iconValue.isEmpty()) return {};
        if (QDir::isAbsolutePath(iconValue)) {
            if (!QFileInfo::exists(iconValue)) return {};
            QIcon icon(iconValue);
            return icon.isNull() ? QIcon() : icon;
        }
        if (QIcon::hasThemeIcon(iconValue)) return QIcon::fromTheme(iconValue);
        for (const QString &ext : {QStringLiteral(".png"), QStringLiteral(".svg"), QStringLiteral(".xpm")}) {
            if (iconValue.endsWith(ext, Qt::CaseInsensitive)) {
                const QString stem = iconValue.left(iconValue.size() - ext.size());
                if (QIcon::hasThemeIcon(stem)) return QIcon::fromTheme(stem);
            }
        }
        // Freedesktop pixmaps fallback.
        const QString pixDir = QStringLiteral("/usr/share/pixmaps/");
        for (const QString &suffix : {QString(), QStringLiteral(".png"), QStringLiteral(".svg"), QStringLiteral(".xpm")}) {
            const QString file = pixDir + iconValue + suffix;
            if (QFileInfo::exists(file)) {
                QIcon icon(file);
                if (!icon.isNull()) return icon;
            }
        }
        return {};
    }

    struct IconSlot {
        QString icon;
        bool visible = false;
        bool ambiguous = false;
    };

    void recordSlot(QHash<QString, IconSlot> &table, const QString &key, const QString &icon, bool visible) {
        if (key.isEmpty() || icon.isEmpty()) return;
        auto it = table.find(key);
        if (it == table.end()) {
            table.insert(key, {icon, visible, false});
            return;
        }
        if (visible && !it->visible) {
            *it = {icon, true, false};
            return;
        }
        if (!visible && it->visible) return;
        if (it->icon != icon) it->ambiguous = true;
    }

    QString lookupSlot(const QHash<QString, IconSlot> &table, const QString &key) {
        if (key.isEmpty()) return {};
        const auto it = table.constFind(key);
        if (it == table.cend() || it->ambiguous) return {};
        return it->icon;
    }

    struct DesktopIconIndex {
        QHash<QString, IconSlot> byPath;
        QHash<QString, IconSlot> byAppDir;
        QHash<QString, IconSlot> byExecName;
        QHash<QString, IconSlot> byAppName;

        static const DesktopIconIndex &instance() {
            static const auto *index = new DesktopIconIndex(build());
            return *index;
        }

        static DesktopIconIndex build() {
            DesktopIconIndex idx;
            QStringList appDirs = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
            for (const QString &extra : {
                     QDir::homePath() + QStringLiteral("/.local/share/flatpak/exports/share/applications"),
                     QStringLiteral("/var/lib/flatpak/exports/share/applications"),
                 }) {
                if (!appDirs.contains(extra)) appDirs.append(extra);
            }

            QSet<QString> seenIds;
            for (const QString &rawDir : appDirs) {
                const QString baseDir = QDir::cleanPath(rawDir);
                if (!QDir(baseDir).exists()) continue;
                QDirIterator it(baseDir, {QStringLiteral("*.desktop")}, QDir::Files, QDirIterator::Subdirectories);
                while (it.hasNext()) {
                    const QString filePath = it.next();
                    QString relId = QDir(baseDir).relativeFilePath(filePath);
                    relId.replace(QLatin1Char('/'), QLatin1Char('-'));
                    // Higher-priority XDG application dirs shadow lower-priority files of the same desktop ID.
                    if (seenIds.contains(relId)) continue;
                    seenIds.insert(relId);
                    idx.parseDesktopFile(filePath);
                }
            }
            return idx;
        }

        void parseDesktopFile(const QString &filePath) {
            QFile file(filePath);
            if (file.size() <= 0 || file.size() > 65536 || !file.open(QIODevice::ReadOnly | QIODevice::Text)) return;

            QString type, icon, exec, tryExec, name, wmClass;
            bool hidden = false;
            bool noDisplay = false;
            bool inEntry = false;

            QTextStream stream(&file);
            while (!stream.atEnd()) {
                const QString line = stream.readLine().trimmed();
                if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
                if (line.startsWith(QLatin1Char('['))) {
                    if (inEntry) break;
                    inEntry = (line == QLatin1String("[Desktop Entry]"));
                    continue;
                }
                if (!inEntry) continue;
                const qsizetype eq = line.indexOf(QLatin1Char('='));
                if (eq <= 0) continue;
                const QStringView key = QStringView(line).left(eq).trimmed();
                const QString val = line.mid(eq + 1).trimmed();
                if (key == u"Type") type = val;
                else if (key == u"Icon") icon = val;
                else if (key == u"Exec") exec = val;
                else if (key == u"TryExec") tryExec = val;
                else if (key == u"Name") name = val;
                else if (key == u"StartupWMClass") wmClass = val;
                else if (key == u"Hidden") hidden = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
                else if (key == u"NoDisplay") noDisplay = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
            }

            if (hidden || type != QLatin1String("Application") || icon.isEmpty()) return;

            const QStringList execTokens = splitExecTokens(exec);
            const QString execCmd = extractExecCommand(execTokens);
            if (isWebAppEntry(execCmd, execTokens, wmClass)) return;

            const bool visible = !noDisplay;
            QStringList cmds;
            if (!tryExec.isEmpty()) cmds.append(tryExec);
            if (!execCmd.isEmpty() && !cmds.contains(execCmd)) cmds.append(execCmd);

            for (const QString &cmd : cmds) {
                const QString cmdBase = QFileInfo(cmd).fileName().toLower();
                if (cmdBase.isEmpty() || isGenericLauncher(cmdBase)) continue;
                recordSlot(byExecName, cmdBase, icon, visible);

                for (const QString &target : resolveCommandTargets(cmd)) {
                    recordSlot(byPath, target, icon, visible);
                    const QString targetBase = QFileInfo(target).fileName().toLower();
                    if (!targetBase.isEmpty() && !isGenericLauncher(targetBase)) {
                        recordSlot(byExecName, targetBase, icon, visible);
                    }
                    const QString dir = QFileInfo(target).absolutePath();
                    if (!isSharedDirectory(dir)) {
                        recordSlot(byAppDir, dir, icon, visible);
                        // Also register the app root when the entry lives inside <app>/bin/.
                        if (QFileInfo(dir).fileName() == QLatin1String("bin")) {
                            const QString root = QFileInfo(dir).absolutePath();
                            if (!isSharedDirectory(root)) recordSlot(byAppDir, root, icon, visible);
                        }
                    }
                }
            }

            if (visible) {
                if (!name.isEmpty() && !name.contains(QLatin1Char(' '))) {
                    const QString lowered = name.toLower();
                    if (!isGenericLauncher(lowered)) recordSlot(byAppName, lowered, icon, true);
                }
                if (!wmClass.isEmpty() && !wmClass.contains(QLatin1Char(' '))) {
                    const QString wmLower = wmClass.toLower();
                    if (!isGenericLauncher(wmLower)) recordSlot(byAppName, wmLower, icon, true);
                    if (const qsizetype dot = wmLower.lastIndexOf(QLatin1Char('.')); dot > 0 && dot + 1 < wmLower.size()) {
                        const QString tail = wmLower.mid(dot + 1);
                        if (!isGenericLauncher(tail) && !isGenericWmTail(tail)) recordSlot(byAppName, tail, icon, true);
                    }
                }
            }
        }

        QIcon resolveForProcess(const QString &path) const {
            const QString cleaned = QDir::cleanPath(path);
            const QString canonical = QFileInfo(cleaned).canonicalFilePath();
            const QString effective = !canonical.isEmpty() ? canonical : cleaned;

            const auto tryIcon = [](const QString &iconName) -> QIcon {
                return iconName.isEmpty() ? QIcon() : loadDesktopIcon(iconName);
            };

            // 1. Exact executable path (including symlink/wrapper target).
            for (const QString &candidate : {effective, cleaned}) {
                if (QIcon icon = tryIcon(lookupSlot(byPath, candidate)); !icon.isNull()) return icon;
            }

            // 2. Private application directory (analogous to macOS .app bundles).
            for (QString dir = QFileInfo(effective).absolutePath(); !isSharedDirectory(dir);) {
                if (QIcon icon = tryIcon(lookupSlot(byAppDir, dir)); !icon.isNull()) return icon;
                const QString parent = QFileInfo(dir).absolutePath();
                if (parent == dir) break;
                dir = parent;
            }

            // 3. Basename from desktop Exec=/TryExec=.
            const QString name = QFileInfo(effective).fileName();
            const QString lower = name.toLower();
            if (!isGenericLauncher(lower)) {
                if (QIcon icon = tryIcon(lookupSlot(byExecName, lower)); !icon.isNull()) return icon;
            }

            // 4. Direct icon-theme match (original Linux behaviour).
            for (const QString &candidate : {name, lower}) {
                if (QIcon::hasThemeIcon(candidate)) return QIcon::fromTheme(candidate);
            }

            // 5. Exact untranslated Name= match (e.g. CLI tools wrapped by a launcher entry).
            if (!isGenericLauncher(lower)) {
                if (QIcon icon = tryIcon(lookupSlot(byAppName, lower)); !icon.isNull()) return icon;
            }

            return {};
        }
    };
#endif

    QIcon genericProgramIcon() {
#ifdef Q_OS_WIN
        return QIcon(new CachedFileIconEngine(QString()));
#elif defined(Q_OS_MACOS)
        return processIconProvider().icon(QAbstractFileIconProvider::File);
#else
        return QIcon(new GenericProgramIconEngine);
#endif
    }

    QIcon lookupProgramIcon(const QString &path) {
        if (path.isEmpty()) return {};
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // A missing file would give an icon that paints nothing.
        if (!QFileInfo::exists(path)) return {};
#ifdef Q_OS_WIN
        return QIcon(new CachedFileIconEngine(path));
#else
        // Only a bundle carries the app's icon, and a helper app nested inside another one shows the outer one.
        if (const qsizetype bundle = path.indexOf(QStringLiteral(".app/"), 0, Qt::CaseInsensitive); bundle > 0)
            return withCachedPixmaps(processIconProvider().icon(QFileInfo(path.left(bundle + 4))));
        return withCachedPixmaps(processIconProvider().icon(QFileInfo(path)));
#endif
#else
        return DesktopIconIndex::instance().resolveForProcess(path);
#endif
    }
} // namespace

QIcon ProcessIcon::ForPath(const QString &path) {
    static auto *cache = new QHash<QString, QIcon>;
    if (const auto cached = cache->constFind(path); cached != cache->cend()) return *cached;
    QIcon icon = lookupProgramIcon(path);
    if (icon.isNull()) {
        static const auto *generic = new QIcon(genericProgramIcon());
        icon = *generic;
    }
    cache->insert(path, icon);
    return icon;
}

void ProcessIcon::DropCachedPixmaps() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    for (auto *engine : std::as_const(cachedFileIconEngines())) engine->dropPixmaps();
#endif
}
