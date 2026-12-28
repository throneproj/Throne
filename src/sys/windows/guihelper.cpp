
#include "include/sys/windows/guihelper.h"

#include <QDir>
#include <QImage>
#include <QPixmap>
#include <QWidget>

#include <string>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

void Windows_QWidget_SetForegroundWindow(QWidget *w) {
    HWND hForgroundWnd = GetForegroundWindow();
    DWORD dwForeID = ::GetWindowThreadProcessId(hForgroundWnd, NULL);
    DWORD dwCurID = ::GetCurrentThreadId();
    const bool attach = dwForeID != 0 && dwForeID != dwCurID &&
        AttachThreadInput(dwCurID, dwForeID, TRUE);
    SetForegroundWindow((HWND) w->winId());
    if (attach) AttachThreadInput(dwCurID, dwForeID, FALSE);
}

int isThisAdmin = -1;

bool Windows_IsInAdmin() {
    if (isThisAdmin >= 0) return isThisAdmin;
    isThisAdmin = IsUserAnAdmin();
    return isThisAdmin;
}

QString Windows_FinalPath(const QString& path) {
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    HANDLE file = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(file, buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(file);
    if (length == 0 || length >= buffer.size()) return {};
    QString result = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length));
    if (result.startsWith(QStringLiteral("\\\\?\\UNC\\"))) return QStringLiteral("\\\\") + result.mid(8);
    if (result.startsWith(QStringLiteral("\\\\?\\"))) return result.mid(4);
    return result;
}

QString Windows_JoinArguments(const QStringList& arguments) {
    QStringList words;
    for (const QString& argument : arguments) {
        if (argument.startsWith('-')) {
            words << argument;
            continue;
        }
        QString path = QDir::toNativeSeparators(argument);
        // The one backslash of "D:\" would escape the closing quote.
        if (path.endsWith('\\')) path += '\\';
        words << '"' + path + '"';
    }
    return words.join(' ');
}

QPixmap Windows_ProgramPixmap(const QString &path, int size) {
    const auto extract = [size](const wchar_t *file, int index) {
        // SHGetFileInfo gives the same picture, but takes some 10 ms and loads other programs' shell extensions.
        HICON icon = nullptr;
        if (SHDefExtractIconW(file, index, 0, &icon, nullptr, static_cast<UINT>(size)) != S_OK) return QPixmap();
        QPixmap pixmap = QPixmap::fromImage(QImage::fromHICON(icon));
        DestroyIcon(icon);
        return pixmap;
    };
    QPixmap pixmap = extract(QDir::toNativeSeparators(path).toStdWString().c_str(), 0);
    if (!pixmap.isNull()) return pixmap;
    SHSTOCKICONINFO info{};
    info.cbSize = sizeof(info);
    if (FAILED(SHGetStockIconInfo(SIID_APPLICATION, SHGSI_ICONLOCATION, &info))) return {};
    return extract(info.szPath, info.iIcon);
}

bool Windows_ClientAreaAnimation() {
    BOOL enabled = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) return true;
    return enabled != FALSE;
}
