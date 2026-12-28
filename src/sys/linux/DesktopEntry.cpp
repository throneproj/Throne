#include "include/sys/linux/DesktopEntry.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>

// AppImage: point at the outer image ($APPIMAGE), not the extracted binary, which disappears after exit.
QString DesktopEntry_Program() {
#ifdef NKR_DESKTOP_EXEC
    return QStringLiteral(NKR_DESKTOP_EXEC);
#else
    const QString image = qEnvironmentVariable("APPIMAGE");
    return image.isEmpty() ? QCoreApplication::applicationFilePath() : image;
#endif
}

// The specification's quoting, and on top of it the escape of every string value, which doubles each backslash again.
static QString quotedWord(QString word) {
    for (const QChar c : {u'\\', u'"', u'`', u'$'}) word.replace(c, QString("\\") + c);
    word.replace("%", "%%").replace("\\", "\\\\");
    return '"' + word + '"';
}

QString DesktopEntry_ExecLine(const QStringList &arguments) {
    QString line = "Exec=" + quotedWord(DesktopEntry_Program());
    for (const QString &argument : arguments) {
        line += ' ' + (argument.startsWith('-') || argument == "%U" ? argument : quotedWord(argument));
    }
    return line;
}

// Also the words inside a launcher's sh -c "...".
static QStringList execWords(const QString &exec) {
    static const QRegularExpression separators(R"([\s"';&|]+)");
    return exec.split(separators);
}

bool DesktopEntry_StartsThisCopy(const QString &exec) {
    const QString program = DesktopEntry_Program();
    if (exec.contains(quotedWord(program))) return true;
    // A bare path with one of the reserved characters is split or changed before it runs.
    static const QRegularExpression reserved(R"([\s"'\\<>~|&;$*?#()`%])");
    return !program.contains(reserved) && execWords(exec).contains(program);
}

bool DesktopEntry_StartsAnotherCopy(const QString &exec) {
    const QString program = DesktopEntry_Program();
    if (DesktopEntry_StartsThisCopy(exec) || QDir::isRelativePath(program)) return false;
    // A folder may be called Throne as well; assignments and paths that the shell still has to expand say nothing.
    static const QRegularExpression otherProgram(R"(^[^~$=]*(/Throne|\.[Aa]pp[Ii]mage)$)");
    const QStringList words = execWords(exec);
    return std::any_of(words.begin(), words.end(), [&program](const QString &word) {
        const QFileInfo file(word);
        return word.contains(otherProgram) && !file.isDir() && file.canonicalFilePath() != program;
    });
}

QHash<QString, QString> DesktopEntry_Read(const QString &path) {
    QHash<QString, QString> keys;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return keys;
    bool inEntry = false;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.startsWith('[')) inEntry = line == "[Desktop Entry]";
        const auto separator = line.indexOf('=');
        if (inEntry && separator > 0 && !line.startsWith('#')) keys.insert(line.left(separator).trimmed(), line.mid(separator + 1).trimmed());
    }
    return keys;
}

bool DesktopEntry_Write(const QString &path, const QStringList &lines, QString *error) {
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error) *error = QString("Could not create %1").arg(dir);
        return false;
    }
    QFile file(path);
    const QByteArray text = ("[Desktop Entry]\n" + lines.join('\n') + '\n').toUtf8();
    if (file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush()) return true;
    if (error) *error = file.errorString();
    return false;
}
