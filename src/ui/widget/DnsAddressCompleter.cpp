#include "include/ui/widget/DnsAddressCompleter.h"

#include "include/configs/DnsAddress.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QStringListModel>
#include <QWidget>

namespace {
    const QString dnsQueryPath = QStringLiteral("/dns-query");

    // Where the address being typed starts in its line.
    qsizetype dnsAddressStart(const QString &line) {
        qsizetype at = line.lastIndexOf(QLatin1Char(',')) + 1;
        while (at < line.size() && line.at(at).isSpace()) ++at;
        return at;
    }

    // An address or a dotted name, so that a scheme half typed is not taken for one.
    bool dnsCompletableHost(const QString &host, Configs::DnsAddress *parsed) {
        if (host.endsWith(QLatin1Char('.')) || !(host.contains(QLatin1Char('.')) || host.contains(QLatin1Char(':')))) return false;
        return Configs::ParseDnsAddress(QStringLiteral("udp://") + host, parsed);
    }

    QStringList dnsAddressCompletions(const QString &typed, const QStringList &known, const QStringList &taken) {
        QStringList found;
        const auto offer = [&](const QString &address) {
            if (address.compare(typed, Qt::CaseInsensitive) == 0) return;
            if (!found.contains(address, Qt::CaseInsensitive) && !taken.contains(address, Qt::CaseInsensitive)) found << address;
        };

        const auto schemeEnd = typed.indexOf(QLatin1String("://"));
        const QString scheme = schemeEnd < 0 ? QString() : typed.left(schemeEnd).toLower();
        const QString rest = schemeEnd < 0 ? typed : typed.mid(schemeEnd + 3);
        const auto slash = rest.indexOf(QLatin1Char('/'));
        const QString host = slash < 0 ? rest : rest.left(slash);
        const QString path = slash < 0 ? QString() : rest.mid(slash);

        static const QStringList openings = {QStringLiteral("https://"), QStringLiteral("h3://"), QStringLiteral("tls://"), QStringLiteral("quic://"),
                                             QStringLiteral("tcp://"), QStringLiteral("udp://"), QStringLiteral("dhcp://auto"), QStringLiteral("localhost")};
        for (const auto &opening : openings) {
            if (opening.startsWith(typed, Qt::CaseInsensitive)) offer(opening);
        }
        for (const auto &server : known) {
            const auto end = server.indexOf(QLatin1String("://"));
            if (server.startsWith(typed, Qt::CaseInsensitive) || (end >= 0 && server.mid(end + 3).startsWith(typed, Qt::CaseInsensitive))) offer(server);
        }

        Configs::DnsAddress parsed;
        if (!dnsCompletableHost(host, &parsed)) return found;
        const QString fullPath = dnsQueryPath.startsWith(path) ? dnsQueryPath : path;
        if (schemeEnd >= 0) {
            if (scheme == QLatin1String("https") || scheme == QLatin1String("h3")) offer(scheme + QStringLiteral("://") + host + fullPath);
        } else if (parsed.port == 0) {
            const bool bareV6 = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['));
            const QString server = bareV6 ? QLatin1Char('[') + host + QLatin1Char(']') : host;
            offer(QStringLiteral("https://") + server + fullPath);
            if (path.isEmpty()) offer(QStringLiteral("tls://") + server);
            offer(QStringLiteral("h3://") + server + fullPath);
            if (path.isEmpty()) offer(QStringLiteral("quic://") + server);
        }
        return found;
    }
}

DnsAddressCompleter::DnsAddressCompleter(QWidget *editor) : QCompleter(editor) {
    suggestions = new QStringListModel(this);
    setModel(suggestions);
    setCompletionMode(PopupCompletion);
    list = popup();
    list->setTextElideMode(Qt::ElideMiddle);
    setWidget(editor);
}

void DnsAddressCompleter::setKnown(const QStringList &servers) {
    known = servers;
}

void DnsAddressCompleter::suggest(const QString &line, const QStringList &taken) {
    suggestions->setStringList(dnsAddressCompletions(line.mid(dnsAddressStart(line)).trimmed(), known, taken));
    setCompletionPrefix(line);
}

// The model holds only what matches already; an empty part keeps every row of it.
QStringList DnsAddressCompleter::splitPath(const QString &) const {
    return {QString()};
}

QString DnsAddressCompleter::pathFromIndex(const QModelIndex &index) const {
    const QString line = completionPrefix();
    return line.left(dnsAddressStart(line)) + index.data(Qt::DisplayRole).toString();
}

bool DnsAddressCompleter::eventFilter(QObject *watched, QEvent *event) {
    if (watched == list && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const QModelIndex current = list->currentIndex();
        if ((key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
            if (key->key() == Qt::Key_Tab) {
                const QString picked = pathFromIndex(current.isValid() ? current : list->model()->index(0, 0));
                list->hide();
                emit activated(picked);
                return true;
            }
            // With nothing highlighted, Enter belongs to the editor; QCompleter would only close the popup.
            if (!current.isValid() && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
                list->hide();
                QCoreApplication::sendEvent(widget(), event);
                return true;
            }
        }
    }
    return QCompleter::eventFilter(watched, event);
}
