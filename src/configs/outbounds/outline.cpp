#include "include/configs/outbounds/outline.h"

#include "3rdparty/fkYAML/node.hpp"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QUrl>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>

#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        // yaml.v2 merge keys resolve in document order, so the Outline validator reads ordered mappings.
        using OutlineYamlNode = fkyaml::basic_node<std::vector, fkyaml::ordered_map>;

        // Share links use either base64 alphabet.
        QString outlineDecodeBase64(const QString &text) {
            auto decoded = DecodeB64IfValid(text, QByteArray::Base64UrlEncoding);
            if (decoded.isEmpty()) decoded = DecodeB64IfValid(text, QByteArray::Base64Encoding);
            return QString::fromUtf8(decoded);
        }

        // The core matches method names exactly; links often upper-case them, and mihomo drops "-ietf".
        QString outlineMethodName(const QString &method) {
            const QString name = method.trimmed().toLower();
            if (name == "chacha20-poly1305") return QStringLiteral("chacha20-ietf-poly1305");
            return name;
        }

        // QJsonDocument writes U+0080..U+00FF as raw UTF-8, which QPlainTextEdit and Go's yaml.v2 can
        // fold or re-encode. Serialize the object, then escape every character outside printable ASCII
        // inside the JSON strings (except the standard escapes Qt already emitted) as \u00XX, so bytes
        // like U+00A0 NBSP and the U+0080..U+009F C1 controls survive byte-for-byte.
        QString serializeJsonAsciiEscaped(const QJsonObject &obj) {
            static const char kHex[] = "0123456789abcdef";
            const QString text = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
            QString out;
            out.reserve(text.size());
            bool inString = false;
            for (qsizetype i = 0; i < text.size(); ++i) {
                const QChar c = text.at(i);
                if (inString) {
                    if (c == u'\\') {
                        // Pass the whole escape pair (\" \\ \b \f \n \r \t \uXXXX) through untouched.
                        out.append(c);
                        if (++i < text.size()) out.append(text.at(i));
                        continue;
                    }
                    if (c == u'"') {
                        inString = false;
                        out.append(c);
                        continue;
                    }
                    if (c.unicode() < 0x20 || c.unicode() >= 0x7F) {
                        const uint value = c.unicode();
                        out += QStringLiteral("\\u");
                        out.append(kHex[(value >> 12) & 0x0F]);
                        out.append(kHex[(value >> 8) & 0x0F]);
                        out.append(kHex[(value >> 4) & 0x0F]);
                        out.append(kHex[value & 0x0F]);
                        continue;
                    }
                } else if (c == u'"') {
                    inString = true;
                }
                out.append(c);
            }
            return out;
        }

        // Structural validation of transport_config mirroring core/internal/outline/transport_yaml.go
        // and golang.getoutline.org/sdk/x/configurl. Never emits ParseDiag or echoes secrets/URLs.
        struct NodeCaps {
            bool valid = false;
            bool stream = false;
            bool packet = false;
            bool fixedEndpoint = false;
            QString error;
        };

        bool isSafeAsciiEcho(const QString &text) {
            if (text.isEmpty() || text.size() > 32) return false;
            for (const QChar c : text) {
                const bool ok = (c >= u'A' && c <= u'Z') || (c >= u'a' && c <= u'z') ||
                                (c >= u'0' && c <= u'9') || c == u'_' || c == u'-';
                if (!ok) return false;
            }
            return true;
        }

        bool isValidHostPort(const QString &text) {
            const QString value = text.trimmed();
            if (value.isEmpty()) return false;
            QString host;
            QString portText;
            bool zoned = false;
            if (value.startsWith(u'[')) {
                const auto close = value.indexOf(u']');
                if (close < 0) return false;
                host = value.mid(1, close - 1);
                const QString rest = value.mid(close + 1);
                if (!rest.startsWith(u':')) return false;
                portText = rest.mid(1);
                zoned = true;
            } else {
                const auto colon = value.lastIndexOf(u':');
                if (colon < 0) return false;
                host = value.left(colon);
                portText = value.mid(colon + 1);
                if (host.contains(u':') || host.contains(u'%')) return false;
            }
            if (host.isEmpty()) return false;
            for (const QChar c : host) {
                const bool ok = (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'z') ||
                                (c >= u'A' && c <= u'Z') || c == u'.' || c == u'-' || c == u':' ||
                                c == u'_' || (zoned && c == u'%');
                if (!ok) return false;
            }
            if (portText.isEmpty()) return false;
            int port = 0;
            for (const QChar c : portText) {
                if (c < u'0' || c > u'9') return false;
                port = port * 10 + (c.unicode() - u'0');
                if (port > 65535) return false;
            }
            return port >= 1 && port <= 65535;
        }

        // Read-only bounded lookup following YAML "<<:" merge keys without copying fkYAML nodes.
        // yaml.v2 walks the pairs in order: the last explicit key wins, and within "<<:" the earliest
        // sequence item wins, since Go walks the list backwards and overwrites.
        const OutlineYamlNode *yamlLookup(const OutlineYamlNode &node, const QString &key, int depth, int &budget,
                                          bool *badKey, bool *exhausted) {
            if (depth > 16 || budget <= 0) {
                if (exhausted != nullptr) *exhausted = true;
                return nullptr;
            }
            --budget;
            if (!node.is_mapping()) return nullptr;
            const OutlineYamlNode *result = nullptr;
            for (const auto &[keyNode, valueNode] : node.as_map()) {
                if (!keyNode.is_string()) {
                    if (badKey != nullptr) *badKey = true;
                    return nullptr;
                }
                const QString keyText = QString::fromStdString(keyNode.as_str());
                if (keyText == key) {
                    result = &valueNode;
                } else if (keyText == QStringLiteral("<<")) {
                    const OutlineYamlNode *found = nullptr;
                    if (valueNode.is_mapping()) {
                        found = yamlLookup(valueNode, key, depth + 1, budget, badKey, exhausted);
                        if ((badKey != nullptr && *badKey) || (exhausted != nullptr && *exhausted)) return nullptr;
                    } else if (valueNode.is_sequence()) {
                        for (const auto &item : valueNode.as_seq()) {
                            found = yamlLookup(item, key, depth + 1, budget, badKey, exhausted);
                            if ((badKey != nullptr && *badKey) || (exhausted != nullptr && *exhausted)) return nullptr;
                            if (found != nullptr) break;
                        }
                    }
                    if (found != nullptr) result = found;
                }
            }
            return result;
        }

        QString yamlText(const OutlineYamlNode &node) {
            return node.is_string() ? QString::fromStdString(node.as_str()) : QString();
        }

        QString invalidYamlError() {
            return QCoreApplication::translate("Validation", "Invalid Outline YAML transport config.");
        }

        QString invalidNodeError() {
            return QCoreApplication::translate("Validation", "Invalid Outline transport node configuration.");
        }

        QString invalidPipelineError() {
            return QCoreApplication::translate("Validation", "Invalid Outline transport pipeline configuration.");
        }

        // gopkg.in/yaml.v2 (YAML 1.1) resolves a plain yes, on, y or 1_000 as a bool or number, where fkYAML keeps it a string.
        bool yamlV11ReadsAsNonString(const QString &value) {
            static const QStringList booleans = {QStringLiteral("y"), QStringLiteral("Y"), QStringLiteral("yes"),
                                                 QStringLiteral("Yes"), QStringLiteral("YES"), QStringLiteral("n"),
                                                 QStringLiteral("N"), QStringLiteral("no"), QStringLiteral("No"),
                                                 QStringLiteral("NO"), QStringLiteral("on"), QStringLiteral("On"),
                                                 QStringLiteral("ON"), QStringLiteral("off"), QStringLiteral("Off"),
                                                 QStringLiteral("OFF")};
            if (booleans.contains(value)) return true;
            if (value.isEmpty()) return false;
            const QChar first = value.at(0);
            if ((first < u'0' || first > u'9') && first != u'+' && first != u'-' && first != u'.') return false;
            QString digits = value;
            digits.remove(u'_');
            // Binary: 0b1010 with an optional sign, or the sign after the prefix as in 0b-1010.
            static const QRegularExpression binaryRe(QRegularExpression::anchoredPattern(QStringLiteral("(?:[-+]?)0[bB][01]+|0b[-+][01]+")));
            if (binaryRe.match(digits).hasMatch()) return true;
            // 0x, 0o and 0O prefixes: the magnitude must fit, with the sign limits of a 64-bit integer.
            static const QRegularExpression prefixedRe(QRegularExpression::anchoredPattern(QStringLiteral("([-+]?)0([xXoO])([0-9A-Fa-f]+)")));
            if (const auto match = prefixedRe.match(digits); match.hasMatch()) {
                const QString sign = match.captured(1);
                const QChar baseChar = match.captured(2).at(0);
                const quint64 base = baseChar == u'x' || baseChar == u'X' ? 16 : 8;
                const quint64 maxMagnitude = std::numeric_limits<quint64>::max();
                quint64 magnitude = 0;
                bool overflow = false;
                for (const QChar c : match.captured(3)) {
                    int digit;
                    if (c >= u'0' && c <= u'9')
                        digit = c.unicode() - u'0';
                    else if (c >= u'a' && c <= u'f')
                        digit = c.unicode() - u'a' + 10;
                    else
                        digit = c.unicode() - u'A' + 10;
                    if (base == 8 && digit > 7) return false;
                    if (magnitude > (maxMagnitude - static_cast<quint64>(digit)) / base) {
                        overflow = true;
                        break;
                    }
                    magnitude = magnitude * base + static_cast<quint64>(digit);
                }
                if (sign.isEmpty()) return !overflow;
                const quint64 signedLimit = sign.at(0) == u'+' ? 9223372036854775807ull : 9223372036854775808ull;
                return !overflow && magnitude <= signedLimit;
            }
            // Decimal and float: yaml.v2 keeps an overflowing 1e999 as a string, so only finite results count.
            static const QRegularExpression floatRe(QRegularExpression::anchoredPattern(QStringLiteral("[-+]?(\\.[0-9]+|[0-9]+(\\.[0-9]*)?)([eE][-+]?[0-9]+)?")));
            if (floatRe.match(digits).hasMatch()) return std::isfinite(std::strtod(digits.toLatin1().constData(), nullptr));
            return false;
        }

        QString yamlV11StringError() {
            return QCoreApplication::translate("Validation", "Put the secret, password and prefix in quotes: the core reads unquoted values such as yes, on or 1_000 as booleans or numbers.");
        }

        // yaml.v2 reads plain scalars as bool or number where fkYAML keeps strings, so mask the quoted
        // scalars out of the raw text and scan the rest: merge keys, plain keys and plain secret values.
        QString yamlV11Problem(const QString &doc) {
            // CRLF and lone CR both become LF, so a value behind them is still seen.
            QString text = doc;
            text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
            text.replace(u'\r', u'\n');

            // One walk over the text. prev is the last appended char that is not a space or tab,
            // gap says the char right before the cursor was one.
            QString masked;
            masked.reserve(text.size());
            QChar prev = u'\n';
            bool gap = false;
            qsizetype i = 0;
            while (i < text.size()) {
                const QChar c = text.at(i);
                // A comment runs to the end of the line; its newline is kept by the next step.
                if (c == u'#' && (prev == u'\n' || gap)) {
                    while (i < text.size() && text.at(i) != u'\n') ++i;
                    continue;
                }
                // A quote opens a scalar only at a token start, so Bob's stays a plain scalar.
                const bool tokenStart = prev == u'\n' || prev == u':' || prev == u'-' || prev == u',' ||
                                        prev == u'[' || prev == u'{' || prev == u'?' || gap;
                if ((c == u'\'' || c == u'"') && tokenStart) {
                    const QChar quote = c;
                    qsizetype j = i + 1;
                    bool closed = false;
                    while (j < text.size()) {
                        if (quote == u'\'') {
                            if (text.at(j) != u'\'') {
                                ++j;
                                continue;
                            }
                            // A doubled '' inside '...' is an escaped quote.
                            if (j + 1 < text.size() && text.at(j + 1) == u'\'') {
                                j += 2;
                                continue;
                            }
                            closed = true;
                            break;
                        }
                        // Inside "..." a backslash escapes the next character.
                        if (text.at(j) == u'\\') {
                            j += 2;
                            continue;
                        }
                        if (text.at(j) == u'"') {
                            closed = true;
                            break;
                        }
                        ++j;
                    }
                    if (!closed) {
                        masked.append(text.mid(i));
                        prev = quote;
                        i = text.size();
                        continue;
                    }
                    // A quoted scalar followed by ':' is a key and keeps its text; a value becomes one Q.
                    qsizetype k = j + 1;
                    while (k < text.size() && (text.at(k) == u' ' || text.at(k) == u'\t')) ++k;
                    const bool isKey = k < text.size() && text.at(k) == u':';
                    masked.append(quote);
                    masked.append(isKey ? text.mid(i + 1, j - i - 1) : QStringLiteral("Q"));
                    masked.append(quote);
                    prev = quote;
                    gap = false;
                    i = j + 1;
                    continue;
                }
                masked.append(c);
                if (c == u' ' || c == u'\t') {
                    gap = true;
                } else {
                    prev = c;
                    gap = false;
                }
                ++i;
            }

            // A quoted "<<" merge key is a plain string key to yaml.v2, not a merge.
            static const QRegularExpression quotedMergeRe(QStringLiteral(R"(["']<<["'][ \t]*:)"),
                                                          QRegularExpression::MultilineOption);
            if (quotedMergeRe.match(masked).hasMatch()) return invalidYamlError();

            // A plain block key that yaml.v2 reads as a bool or number.
            static const QRegularExpression plainKeyRe(QStringLiteral(R"((?:^|[\s{,]|-[ \t]+)([^\s"'#,\[\]{}:&*!|>?][^\s,\[\]{}:]*)[ \t]*:(?=[ \t\n]|$))"),
                                                       QRegularExpression::MultilineOption);
            // An explicit "? key" line carries no colon of its own.
            static const QRegularExpression explicitKeyRe(QStringLiteral(R"((?:^|[\s{,]|-[ \t]+)\?[ \t]+([^\s"'#,\[\]{}:&*!|>?][^\s,\[\]{}]*)[ \t]*$)"),
                                                          QRegularExpression::MultilineOption);
            const auto checkKeys = [](const QRegularExpression &re, const QString &scan) {
                for (auto it = re.globalMatch(scan); it.hasNext();) {
                    if (yamlV11ReadsAsNonString(it.next().captured(1))) return true;
                }
                return false;
            };
            if (checkKeys(plainKeyRe, masked) || checkKeys(explicitKeyRe, masked)) return invalidYamlError();

            // Anchors on plain scalars, so an aliased secret value can still be resolved.
            static const QRegularExpression anchorRe(QStringLiteral(R"(&([^\s,\[\]{}]+)[ \t]+([^\s"'|>!*&,\[\]{}][^\s,\[\]{}]*)[ \t]*(?=$|[,}\]]))"),
                                                     QRegularExpression::MultilineOption);
            QHash<QString, QString> anchors;
            for (auto it = anchorRe.globalMatch(masked); it.hasNext();) {
                const auto match = it.next();
                anchors.insert(match.captured(1), match.captured(2));
            }

            // A plain secret, password or prefix value, possibly aliased or on the next line.
            static const QRegularExpression secretValueRe(QStringLiteral(R"((?:^|[\s{,])["']?(?:secret|password|prefix)["']?[ \t]*:\s*(?:&[^\s,\[\]{}]+[ \t]+)?(\*[^\s,\[\]{}]+|[^\s"'|>!*&,\[\]{}][^\s,\[\]{}]*)[ \t]*(?=$|[,}\]]))"),
                                                          QRegularExpression::MultilineOption);
            for (auto it = secretValueRe.globalMatch(masked); it.hasNext();) {
                QString value = it.next().captured(1);
                if (value.startsWith(u'*')) {
                    const QString alias = value.mid(1);
                    if (!anchors.contains(alias)) continue;
                    value = anchors.value(alias);
                }
                if (yamlV11ReadsAsNonString(value)) return yamlV11StringError();
            }
            return {};
        }

        QString unsupportedTransportError(const QString &typeName) {
            if (isSafeAsciiEcho(typeName))
                return QCoreApplication::translate("Validation", "Unsupported Outline transport: %1.").arg(typeName);
            return QCoreApplication::translate("Validation", "Unsupported Outline transport.");
        }

        // SDK v0.4.0 opaque pipeline options after the scheme ':': known keys only, no duplicates,
        // required keys present with non-empty values; '+' becomes a space before percent-decoding.
        bool parseStrictQueryOptions(const QString &opaque, const QStringList &allowedKeys,
                                     const QStringList &requiredKeys, QString *error) {
            if (opaque.isEmpty()) {
                if (requiredKeys.isEmpty()) return true;
                if (error != nullptr) *error = invalidPipelineError();
                return false;
            }
            const auto validPercentEscapes = [](const QString &s) {
                for (qsizetype i = 0; i < s.size(); ++i) {
                    if (s.at(i) != u'%') continue;
                    if (i + 2 >= s.size()) return false;
                    const auto isHex = [](QChar c) {
                        return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
                    };
                    if (!isHex(s.at(i + 1)) || !isHex(s.at(i + 2))) return false;
                    i += 2;
                }
                return true;
            };
            QStringList seen;
            for (const QString &pair : opaque.split(u'&')) {
                if (pair.isEmpty()) continue;
                const auto eq = pair.indexOf(u'=');
                QString rawKey = eq < 0 ? pair : pair.left(eq);
                QString value = eq < 0 ? QString() : pair.mid(eq + 1);
                if (!validPercentEscapes(rawKey) || !validPercentEscapes(value)) {
                    if (error != nullptr) *error = invalidPipelineError();
                    return false;
                }
                rawKey.replace(u'+', u' ');
                const QString key = QUrl::fromPercentEncoding(rawKey.toUtf8()).toLower();
                if (!allowedKeys.contains(key) || seen.contains(key)) {
                    if (error != nullptr) *error = invalidPipelineError();
                    return false;
                }
                seen.append(key);
                if (requiredKeys.contains(key) && value.isEmpty()) {
                    if (error != nullptr) *error = invalidPipelineError();
                    return false;
                }
                value.replace(u'+', u' ');
                (void)QUrl::fromPercentEncoding(value.toUtf8());
            }
            for (const QString &key : requiredKeys) {
                if (!seen.contains(key)) {
                    if (error != nullptr) *error = invalidPipelineError();
                    return false;
                }
            }
            return true;
        }

        // One full-document walk sharing the lookup budget and the depth cap: every mapping key must
        // be a string, and every "<<:" value must be a mapping or a sequence whose items are mappings.
        bool checkYamlStructure(const OutlineYamlNode &node, int depth, int &budget, QString *error) {
            if (depth > 16 || budget <= 0) {
                if (error != nullptr) *error = invalidYamlError();
                return false;
            }
            --budget;
            if (node.is_mapping()) {
                for (const auto &[keyNode, valueNode] : node.as_map()) {
                    if (!keyNode.is_string()) {
                        if (error != nullptr) *error = invalidYamlError();
                        return false;
                    }
                    if (QString::fromStdString(keyNode.as_str()) == QStringLiteral("<<")) {
                        // yaml.v2 refuses an alias to a sequence as a merge value.
                        if (valueNode.is_alias() && valueNode.is_sequence()) {
                            if (error != nullptr) *error = invalidYamlError();
                            return false;
                        }
                        if (valueNode.is_mapping()) {
                            if (!checkYamlStructure(valueNode, depth + 1, budget, error)) return false;
                        } else if (valueNode.is_sequence()) {
                            for (const auto &item : valueNode.as_seq()) {
                                if (!item.is_mapping()) {
                                    if (error != nullptr) *error = invalidYamlError();
                                    return false;
                                }
                                if (!checkYamlStructure(item, depth + 1, budget, error)) return false;
                            }
                        } else {
                            if (error != nullptr) *error = invalidYamlError();
                            return false;
                        }
                        continue;
                    }
                    if (!checkYamlStructure(valueNode, depth + 1, budget, error)) return false;
                }
                return true;
            }
            if (node.is_sequence()) {
                for (const auto &item : node.as_seq()) {
                    if (!checkYamlStructure(item, depth + 1, budget, error)) return false;
                }
            }
            return true;
        }

        QString validatePipelinePart(const QString &part) {
            const QString value = part.trimmed();
            if (value.isEmpty()) return invalidPipelineError();
            const auto colon = value.indexOf(u':');
            const QString scheme = (colon < 0 ? value : value.left(colon)).trimmed().toLower();
            static const QStringList schemes = {
                QStringLiteral("disorder"), QStringLiteral("do53"), QStringLiteral("doh"),
                QStringLiteral("h2connect"), QStringLiteral("h3connect"), QStringLiteral("httpconnect"),
                QStringLiteral("override"), QStringLiteral("socks5"), QStringLiteral("split"),
                QStringLiteral("ss"), QStringLiteral("tls"), QStringLiteral("tlsfrag"), QStringLiteral("ws")};
            if (!schemes.contains(scheme)) return unsupportedTransportError(QString());
            const QString opaque = colon < 0 ? QString() : value.mid(colon + 1);
            if (scheme == QStringLiteral("ss")) {
                if (!value.startsWith(QStringLiteral("ss://"), Qt::CaseInsensitive)) return invalidPipelineError();
                QString body = value.mid(5);
                if (const auto frag = body.indexOf(u'#'); frag >= 0) body.truncate(frag);
                QString query;
                if (const auto q = body.indexOf(u'?'); q >= 0) {
                    query = body.mid(q + 1);
                    body.truncate(q);
                }
                QString method;
                QString password;
                QString hostPort;
                if (body.contains(u'@')) {
                    const auto at = body.lastIndexOf(u'@');
                    const QString userinfo = body.left(at);
                    hostPort = body.mid(at + 1);
                    if (const auto slash = hostPort.indexOf(u'/'); slash >= 0) hostPort.truncate(slash);
                    if (userinfo.contains(u':')) {
                        const auto sep = userinfo.indexOf(u':');
                        method = QUrl::fromPercentEncoding(userinfo.left(sep).toUtf8());
                        password = QUrl::fromPercentEncoding(userinfo.mid(sep + 1).toUtf8());
                    } else {
                        const QString decoded = outlineDecodeBase64(userinfo);
                        const auto dcolon = decoded.indexOf(u':');
                        if (decoded.isEmpty() || dcolon < 0) return invalidPipelineError();
                        method = decoded.left(dcolon);
                        password = decoded.mid(dcolon + 1);
                    }
                } else {
                    QString token = body;
                    if (token.endsWith(u'/')) token.chop(1);
                    const QString decoded = outlineDecodeBase64(token);
                    const auto at = decoded.lastIndexOf(u'@');
                    if (decoded.isEmpty() || at < 0) return invalidPipelineError();
                    const QString userinfo = decoded.left(at);
                    hostPort = decoded.mid(at + 1);
                    if (const auto slash = hostPort.indexOf(u'/'); slash >= 0) hostPort.truncate(slash);
                    if (const auto q = hostPort.indexOf(u'?'); q >= 0) hostPort.truncate(q);
                    if (const auto hash = hostPort.indexOf(u'#'); hash >= 0) hostPort.truncate(hash);
                    const auto dcolon = userinfo.indexOf(u':');
                    if (dcolon < 0) return invalidPipelineError();
                    method = userinfo.left(dcolon);
                    password = userinfo.mid(dcolon + 1);
                }
                if (!isValidHostPort(hostPort)) return invalidPipelineError();
                const QString normMethod = outlineMethodName(method);
                if (!outlineMethods.contains(normMethod) || password.isEmpty()) return invalidPipelineError();
                for (const QString &pair : query.split(u'&')) {
                    const auto eq = pair.indexOf(u'=');
                    if (eq < 0 || pair.left(eq) != QStringLiteral("prefix")) continue;
                    const QByteArray prefixBytes = DecodeOutlinePrefixPercent(pair.mid(eq + 1).toUtf8());
                    const int salt = OutlineCipherSaltSize(normMethod);
                    if (salt > 0 && prefixBytes.size() > salt - 4) return invalidPipelineError();
                }
                return {};
            }
            QString optionError;
            if (scheme == QStringLiteral("ws") || scheme == QStringLiteral("tls") ||
                scheme == QStringLiteral("override") || scheme == QStringLiteral("do53") ||
                scheme == QStringLiteral("doh")) {
                static const QStringList tcpPathKeys = {QStringLiteral("tcp_path"), QStringLiteral("udp_path")};
                static const QStringList tcpPathRequired = {QStringLiteral("tcp_path")};
                static const QStringList sniCertKeys = {QStringLiteral("sni"), QStringLiteral("certname")};
                static const QStringList hostPortKeys = {QStringLiteral("host"), QStringLiteral("port")};
                static const QStringList addressKeys = {QStringLiteral("address")};
                static const QStringList addressRequired = {QStringLiteral("address")};
                static const QStringList addressNameKeys = {QStringLiteral("address"), QStringLiteral("name")};
                static const QStringList nameRequired = {QStringLiteral("name")};
                static const QStringList noRequired;
                if (scheme == QStringLiteral("ws")) {
                    // Opaque options only; a ws:// URL with a path is rejected like the SDK.
                    if (!parseStrictQueryOptions(opaque, tcpPathKeys, tcpPathRequired, &optionError)) return optionError;
                } else if (scheme == QStringLiteral("tls")) {
                    if (!parseStrictQueryOptions(opaque, sniCertKeys, noRequired, &optionError)) return optionError;
                } else if (scheme == QStringLiteral("override")) {
                    if (!parseStrictQueryOptions(opaque, hostPortKeys, noRequired, &optionError)) return optionError;
                } else if (scheme == QStringLiteral("do53")) {
                    if (!parseStrictQueryOptions(opaque, addressKeys, addressRequired, &optionError)) return optionError;
                } else {
                    if (!parseStrictQueryOptions(opaque, addressNameKeys, nameRequired, &optionError)) return optionError;
                }
                return {};
            }
            if (scheme == QStringLiteral("tlsfrag") || scheme == QStringLiteral("disorder")) {
                if (colon < 0 || opaque.isEmpty()) return invalidPipelineError();
                bool ok = false;
                (void)opaque.toInt(&ok, 10);
                if (!ok) return invalidPipelineError();
                return {};
            }
            if (scheme == QStringLiteral("socks5") || scheme == QStringLiteral("httpconnect") ||
                scheme == QStringLiteral("h2connect") || scheme == QStringLiteral("h3connect")) {
                const QUrl url(value, QUrl::StrictMode);
                if (!url.isValid() || url.host().isEmpty()) return invalidPipelineError();
                const int port = url.port();
                if (port != -1 && (port < 1 || port > 65535)) return invalidPipelineError();
                return {};
            }
            if (scheme == QStringLiteral("split")) {
                if (colon < 0) return invalidPipelineError();
                const QString body = value.mid(colon + 1);
                if (body.isEmpty()) return invalidPipelineError();
                for (const QString &item : body.split(u',')) {
                    const QString trimmedItem = item.trimmed();
                    if (trimmedItem.isEmpty()) return invalidPipelineError();
                    const auto parts = trimmedItem.split(u'*');
                    if (parts.size() > 2) return invalidPipelineError();
                    bool ok = false;
                    if (parts.size() == 2) {
                        const int count = parts.at(0).trimmed().toInt(&ok, 10);
                        if (!ok || count < 0) return invalidPipelineError();
                        (void)parts.at(1).trimmed().toLongLong(&ok, 10);
                        if (!ok) return invalidPipelineError();
                    } else {
                        (void)parts.at(0).trimmed().toLongLong(&ok, 10);
                        if (!ok) return invalidPipelineError();
                    }
                }
                return {};
            }
            return {};
        }

        QString validatePipeline(const QString &text) {
            static const QStringList proxyHops = {
                QStringLiteral("ss"), QStringLiteral("socks5"), QStringLiteral("httpconnect"),
                QStringLiteral("h2connect"), QStringLiteral("h3connect")};
            bool hasProxyHop = false;
            for (const QString &part : text.split(u'|')) {
                const QString value = part.trimmed();
                if (value.isEmpty()) return invalidPipelineError();
                const auto colon = value.indexOf(u':');
                const QString scheme = (colon < 0 ? value : value.left(colon)).trimmed().toLower();
                if (proxyHops.contains(scheme)) hasProxyHop = true;
                if (auto message = validatePipelinePart(value); !message.isEmpty()) return message;
            }
            if (!hasProxyHop)
                return QCoreApplication::translate("Validation", "The transport pipeline requires at least one proxy hop (ss, socks5, httpconnect, h2connect, or h3connect).");
            return {};
        }

        NodeCaps validateNode(const OutlineYamlNode &node, bool requireProxy, int &budget, int depth = 0) {
            NodeCaps caps;
            if (depth > 16) {
                caps.error = invalidYamlError();
                return caps;
            }
            bool badKey = false;
            bool exhausted = false;
            const OutlineYamlNode *typeNode = yamlLookup(node, QStringLiteral("$type"), 0, budget, &badKey, &exhausted);
            if (badKey || exhausted) {
                caps.error = invalidYamlError();
                return caps;
            }
            if (typeNode == nullptr || !typeNode->is_string()) {
                caps.error = invalidNodeError();
                return caps;
            }
            // Exact match, like the Go core, so "$type: ' shadowsocks'" fails just like Go.
            const QString typeName = yamlText(*typeNode);
            if (typeName.isEmpty()) {
                caps.error = invalidNodeError();
                return caps;
            }
            if (requireProxy && typeName != QStringLiteral("shadowsocks") && typeName != QStringLiteral("tcpudp")) {
                caps.error = unsupportedTransportError(typeName);
                return caps;
            }
            if (typeName == QStringLiteral("tcpudp")) {
                bool hasTcp = false;
                bool hasUdp = false;
                const OutlineYamlNode *tcpNode = yamlLookup(node, QStringLiteral("tcp"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (tcpNode != nullptr) {
                    if (!tcpNode->is_mapping()) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                    const NodeCaps tcpCaps = validateNode(*tcpNode, true, budget, depth + 1);
                    if (!tcpCaps.valid || !tcpCaps.stream) {
                        caps.error = tcpCaps.error.isEmpty() ? invalidNodeError() : tcpCaps.error;
                        return caps;
                    }
                    hasTcp = true;
                }
                const OutlineYamlNode *udpNode = yamlLookup(node, QStringLiteral("udp"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (udpNode != nullptr) {
                    if (!udpNode->is_mapping()) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                    const NodeCaps udpCaps = validateNode(*udpNode, true, budget, depth + 1);
                    if (!udpCaps.valid || !udpCaps.packet) {
                        caps.error = udpCaps.error.isEmpty() ? invalidNodeError() : udpCaps.error;
                        return caps;
                    }
                    hasUdp = true;
                }
                if (!hasTcp && !hasUdp) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                caps.valid = true;
                caps.stream = hasTcp;
                caps.packet = hasUdp;
                return caps;
            }
            if (typeName == QStringLiteral("shadowsocks")) {
                const OutlineYamlNode *cipherNode = yamlLookup(node, QStringLiteral("cipher"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                // Go's stringField falls back to "method" when cipher is missing, null, non-string or blank.
                if (cipherNode == nullptr || cipherNode->is_null() || !cipherNode->is_string() ||
                    yamlText(*cipherNode).trimmed().isEmpty()) {
                    cipherNode = yamlLookup(node, QStringLiteral("method"), 0, budget, &badKey, &exhausted);
                    if (badKey || exhausted) {
                        caps.error = invalidYamlError();
                        return caps;
                    }
                }
                if (cipherNode == nullptr || !cipherNode->is_string()) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                const QString cipher = outlineMethodName(yamlText(*cipherNode));
                if (!outlineMethods.contains(cipher)) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                QString secret;
                const OutlineYamlNode *secretNode = yamlLookup(node, QStringLiteral("secret"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (secretNode != nullptr && !secretNode->is_null()) {
                    if (!secretNode->is_string()) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                    secret = yamlText(*secretNode);
                }
                if (secret.isEmpty()) {
                    const OutlineYamlNode *passwordNode = yamlLookup(node, QStringLiteral("password"), 0, budget, &badKey, &exhausted);
                    if (badKey || exhausted) {
                        caps.error = invalidYamlError();
                        return caps;
                    }
                    if (passwordNode != nullptr && !passwordNode->is_null()) {
                        if (!passwordNode->is_string()) {
                            caps.error = invalidNodeError();
                            return caps;
                        }
                        secret = yamlText(*passwordNode);
                    }
                }
                if (secret.isEmpty()) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                const OutlineYamlNode *prefixNode = yamlLookup(node, QStringLiteral("prefix"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (prefixNode != nullptr && !prefixNode->is_null()) {
                    if (!prefixNode->is_string()) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                    const QString prefixText = yamlText(*prefixNode);
                    QString prefixError;
                    const QByteArray decoded = DecodeOutlinePrefixJson(prefixText, &prefixError);
                    if (!prefixError.isEmpty()) {
                        caps.error = prefixError;
                        return caps;
                    }
                    const int salt = OutlineCipherSaltSize(cipher);
                    if (salt > 0 && decoded.size() > salt - 4) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                }
                const OutlineYamlNode *endpointNode = yamlLookup(node, QStringLiteral("endpoint"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (endpointNode == nullptr) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                if (endpointNode->is_string()) {
                    if (!isValidHostPort(yamlText(*endpointNode))) {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                    caps.valid = true;
                    caps.stream = true;
                    caps.packet = true;
                    return caps;
                }
                if (endpointNode->is_mapping()) {
                    const NodeCaps nested = validateNode(*endpointNode, false, budget, depth + 1);
                    if (!nested.valid || !nested.fixedEndpoint || (!nested.stream && !nested.packet)) {
                        caps.error = nested.error.isEmpty() ? invalidNodeError() : nested.error;
                        return caps;
                    }
                    caps.valid = true;
                    caps.stream = nested.stream;
                    caps.packet = nested.packet;
                    return caps;
                }
                caps.error = invalidNodeError();
                return caps;
            }
            if (typeName == QStringLiteral("websocket")) {
                const OutlineYamlNode *urlNode = yamlLookup(node, QStringLiteral("url"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (urlNode == nullptr || !urlNode->is_string()) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                const QUrl url(yamlText(*urlNode).trimmed(), QUrl::StrictMode);
                const QString urlScheme = url.scheme();
                const int urlPort = url.port();
                if (!url.isValid() || url.host().isEmpty() ||
                    (urlScheme != QStringLiteral("ws") && urlScheme != QStringLiteral("wss") &&
                     urlScheme != QStringLiteral("http") && urlScheme != QStringLiteral("https")) ||
                    (urlPort != -1 && (urlPort < 1 || urlPort > 65535))) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                const OutlineYamlNode *endpointNode = yamlLookup(node, QStringLiteral("endpoint"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (endpointNode != nullptr && !endpointNode->is_null()) {
                    if (endpointNode->is_string()) {
                        if (!isValidHostPort(yamlText(*endpointNode))) {
                            caps.error = invalidNodeError();
                            return caps;
                        }
                    } else if (endpointNode->is_mapping()) {
                        const NodeCaps nested = validateNode(*endpointNode, false, budget, depth + 1);
                        if (!nested.valid || !nested.fixedEndpoint || !nested.stream) {
                            caps.error = nested.error.isEmpty() ? invalidNodeError() : nested.error;
                            return caps;
                        }
                    } else {
                        caps.error = invalidNodeError();
                        return caps;
                    }
                }
                caps.valid = true;
                caps.stream = true;
                caps.packet = true;
                caps.fixedEndpoint = true;
                return caps;
            }
            if (typeName == QStringLiteral("tcp") || typeName == QStringLiteral("udp")) {
                const OutlineYamlNode *endpointNode = yamlLookup(node, QStringLiteral("endpoint"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) {
                    caps.error = invalidYamlError();
                    return caps;
                }
                if (endpointNode == nullptr || !endpointNode->is_string() || !isValidHostPort(yamlText(*endpointNode))) {
                    caps.error = invalidNodeError();
                    return caps;
                }
                caps.valid = true;
                caps.stream = typeName == QStringLiteral("tcp");
                caps.packet = typeName == QStringLiteral("udp");
                caps.fixedEndpoint = true;
                return caps;
            }
            caps.error = unsupportedTransportError(typeName);
            return caps;
        }
    }

    bool IsOutlineShadowsocksLink(const QString &link) {
        if (!link.startsWith(QStringLiteral("ss://"))) return false;
        const QString withoutFragment = SubStrBefore(link, "#");
        // The raw query, split on '&' and '=' by hand, before any UTF-8 decoding.
        const auto scan = [](const QString &query) {
            for (const QString &pair : query.split(u'&')) {
                const auto eq = pair.indexOf(u'=');
                const QString key = eq < 0 ? pair : pair.left(eq);
                const QString value = eq < 0 ? QString() : pair.mid(eq + 1);
                if (key == "prefix") return true;
                if (key == "outline" && (value == "1" || value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)) return true;
            }
            return false;
        };
        if (withoutFragment.contains(u'?') && scan(SubStrAfter(withoutFragment, "?"))) return true;
        // v2rayN base64 form: the markers can also sit inside the decoded URL's own query.
        const QString body = SubStrAfter(SubStrBefore(withoutFragment, "?"), "://");
        if (!body.isEmpty() && !body.contains(u'@')) {
            const QString decoded = outlineDecodeBase64(body);
            if (decoded.contains(u'?') && scan(SubStrAfter(decoded, "?"))) return true;
        }
        return false;
    }

    QByteArray DecodeOutlinePrefixJson(const QString &text, QString *error) {
        QByteArray out;
        out.reserve(text.size());
        for (const QChar c : text) {
            if (c.unicode() > 0x00FF) {
                if (error != nullptr)
                    *error = QCoreApplication::translate("Validation", "The prefix contains the character U+%1, which is outside the 0x00-0xFF byte range.").arg(QString::number(c.unicode(), 16).toUpper());
                return {};
            }
            out.append(static_cast<char>(c.unicode()));
        }
        return out;
    }

    QString EncodeOutlinePrefixJson(const QByteArray &prefix) {
        return QString::fromLatin1(prefix.constData(), prefix.size());
    }

    QByteArray DecodeOutlinePrefixPercent(const QByteArray &rawPercentEncoded) {
        // Percent-decode the %XX pairs (either hex case) into raw bytes; a lone or malformed '%' stays literal.
        static const auto hexValue = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        QByteArray raw;
        raw.reserve(rawPercentEncoded.size());
        const qsizetype n = rawPercentEncoded.size();
        for (qsizetype i = 0; i < n; ++i) {
            if (rawPercentEncoded.at(i) == '%' && i + 2 < n) {
                const int high = hexValue(rawPercentEncoded.at(i + 1));
                const int low = hexValue(rawPercentEncoded.at(i + 2));
                if (high >= 0 && low >= 0) {
                    raw.append(static_cast<char>((high << 4) | low));
                    i += 2;
                    continue;
                }
            }
            raw.append(rawPercentEncoded.at(i));
        }

        // Official links encode the prefix as code points U+0000..U+00FF in UTF-8 (0xDC -> U+00DC ->
        // %C3%9C). When the raw bytes are strict UTF-8 with no replacement characters and every code
        // point fits 0x00..0xFF, fold them back to bytes; otherwise (legacy raw %DC%A8, or code points
        // above 0xFF) keep the raw bytes so both link flavours import accurately.
        QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString decoded = decoder.decode(QByteArrayView(raw));
        if (!decoder.hasError() && !decoded.contains(QChar(0xFFFD))) {
            bool byteRange = true;
            for (const QChar c : decoded) {
                if (c.unicode() > 0x00FF || c.isSurrogate()) {
                    byteRange = false;
                    break;
                }
            }
            if (byteRange) {
                QByteArray out;
                out.reserve(decoded.size());
                for (const QChar c : decoded) out.append(static_cast<char>(c.unicode()));
                return out;
            }
        }
        return raw;
    }

    QByteArray EncodeOutlinePrefixPercent(const QByteArray &prefix) {
        static const char kHex[] = "0123456789ABCDEF";
        // The official access key expresses the prefix as the code points U+0000..U+00FF, UTF-8 encoded
        // and then percent-encoded: 0xDC -> U+00DC -> %C3%9C, 0xA8 -> U+00A8 -> %C2%A8.
        const QByteArray utf8 = EncodeOutlinePrefixJson(prefix).toUtf8();
        QByteArray out;
        out.reserve(utf8.size());
        for (const char raw : utf8) {
            const auto byte = static_cast<uint8_t>(raw);
            const bool unreserved = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                                    (byte >= '0' && byte <= '9') || byte == '-' || byte == '.' || byte == '_' || byte == '~';
            if (unreserved) {
                out.append(raw);
            } else {
                out.append('%');
                out.append(kHex[byte >> 4]);
                out.append(kHex[byte & 0x0F]);
            }
        }
        return out;
    }

    QString FormatOutlinePrefixForEdit(const QByteArray &prefix) {
        static const char kHex[] = "0123456789abcdef";
        QString out;
        out.reserve(prefix.size() * 4);
        for (const char raw : prefix) {
            const auto byte = static_cast<uint8_t>(raw);
            if (byte == '\\') {
                out += QStringLiteral("\\\\");
            } else if (byte == '\r') {
                out += QStringLiteral("\\r");
            } else if (byte == '\n') {
                out += QStringLiteral("\\n");
            } else if (byte == '\t') {
                out += QStringLiteral("\\t");
            } else if (byte >= 0x20 && byte <= 0x7E) {
                out.append(raw);
            } else {
                out += QStringLiteral("\\x");
                out.append(kHex[byte >> 4]);
                out.append(kHex[byte & 0x0F]);
            }
        }
        return out;
    }

    bool ParseOutlinePrefixFromEdit(const QString &text, QByteArray &out, QString *error) {
        out.clear();
        const qsizetype n = text.size();
        const auto fail = [&](const QString &message) {
            out.clear();
            if (error != nullptr) *error = message;
            return false;
        };
        const auto hexDigit = [](QChar c) -> int {
            if (c >= u'0' && c <= u'9') return c.unicode() - u'0';
            if (c >= u'a' && c <= u'f') return c.unicode() - u'a' + 10;
            if (c >= u'A' && c <= u'F') return c.unicode() - u'A' + 10;
            return -1;
        };
        qsizetype i = 0;
        while (i < n) {
            const QChar c = text.at(i);
            if (c != u'\\') {
                if (c.unicode() > 0x00FF)
                    return fail(QCoreApplication::translate("Validation", "The prefix contains the character U+%1, which is outside the 0x00-0xFF byte range.").arg(QString::number(c.unicode(), 16).toUpper()));
                out.append(static_cast<char>(c.unicode()));
                ++i;
                continue;
            }
            if (++i == n) return fail(QCoreApplication::translate("Validation", "A backslash at the end has nothing to escape."));
            const QChar escape = text.at(i++);
            switch (escape.unicode()) {
            case u'\\':
                out.append('\\');
                break;
            case u'r':
                out.append('\r');
                break;
            case u'n':
                out.append('\n');
                break;
            case u't':
                out.append('\t');
                break;
            case u'x': {
                if (i + 1 >= n) return fail(QCoreApplication::translate("Validation", "The \\xHH escape needs two hex digits."));
                const int high = hexDigit(text.at(i));
                const int low = hexDigit(text.at(i + 1));
                if (high < 0 || low < 0) return fail(QCoreApplication::translate("Validation", "The \\xHH escape needs two hex digits."));
                i += 2;
                out.append(static_cast<char>((high << 4) | low));
                break;
            }
            case u'u': {
                if (i + 3 >= n) return fail(QCoreApplication::translate("Validation", "The \\u00HH escape needs four hex digits."));
                int value = 0;
                for (int k = 0; k < 4; ++k) {
                    const int digit = hexDigit(text.at(i + k));
                    if (digit < 0) return fail(QCoreApplication::translate("Validation", "The \\u00HH escape needs four hex digits."));
                    value = value * 16 + digit;
                }
                i += 4;
                if (value > 0x00FF)
                    return fail(QCoreApplication::translate("Validation", "\\uXXXX only takes values up to 0xFF; use \\xHH instead."));
                out.append(static_cast<char>(value));
                break;
            }
            default:
                return fail(QCoreApplication::translate("Validation", "Unknown escape sequence \\%1.").arg(QString(escape)));
            }
        }
        return true;
    }

    int OutlineCipherSaltSize(const QString &method) {
        if (method == "aes-128-gcm") return 16;
        if (method == "aes-192-gcm") return 24;
        if (method == "aes-256-gcm" || method == "chacha20-ietf-poly1305") return 32;
        return 0;
    }

    QString ExtractOutlineTransportSummary(const QString &transportConfig) {
        const QString text = transportConfig.trimmed();
        if (text.isEmpty()) return {};

        // A configurl= inside the config wraps the real share link; unwrap it first.
        QString body = text;
        const QString marker = QStringLiteral("configurl=");
        if (const auto mark = body.indexOf(marker); mark >= 0) {
            QString rest = body.mid(mark + marker.size());
            qsizetype cut = -1;
            for (qsizetype i = 0; i < rest.size(); ++i) {
                const QChar c = rest.at(i);
                if (c == u'\n' || c == u'\r' || c == u' ' || c == u'\t') {
                    cut = i;
                    break;
                }
            }
            if (cut >= 0) rest.truncate(cut);
            body = rest.trimmed();
        }

        // Share links (ss://, wss://, vmess://, ...): keep the scheme and host only, never the userinfo,
        // path, query or fragment, so no secret path or password leaks into the display.
        const auto sep = body.indexOf(QStringLiteral("://"));
        if (sep > 0) {
            const QString scheme = body.left(sep);
            bool schemeClean = !scheme.isEmpty();
            for (const QChar c : scheme) {
                const bool ok = (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') ||
                                c == u'+' || c == u'-' || c == u'.';
                if (!ok) {
                    schemeClean = false;
                    break;
                }
            }
            if (schemeClean) {
                const bool wsLike = scheme == "ws" || scheme == "wss" || scheme == "http" || scheme == "https";
                QString rest = body.mid(sep + 3);
                if (const auto frag = rest.indexOf(u'#'); frag >= 0) rest.truncate(frag);
                if (const auto query = rest.indexOf(u'?'); query >= 0) rest.truncate(query);
                // ss:// and socks5:// bodies without '@' hide their userinfo in base64 (v2rayN form,
                // optionally followed by /?prefix=...): decode the token before /?# and keep only the
                // host:port after the last '@'. Raw base64 credentials must never reach the display.
                if (!rest.contains(u'@') && (scheme == "ss" || scheme == "socks5")) {
                    QString token = rest;
                    if (const auto path = token.indexOf(u'/'); path >= 0) token.truncate(path);
                    const QString decoded = outlineDecodeBase64(token);
                    const auto at = decoded.lastIndexOf(u'@');
                    if (!decoded.isEmpty() && at >= 0) {
                        QString host = decoded.mid(at + 1);
                        if (const auto frag = host.indexOf(u'#'); frag >= 0) host.truncate(frag);
                        if (const auto query = host.indexOf(u'?'); query >= 0) host.truncate(query);
                        if (const auto path = host.indexOf(u'/'); path >= 0) host.truncate(path);
                        if (!host.isEmpty()) return host;
                    }
                    return QCoreApplication::translate("Validation", "SDK pipeline");
                }
                // The userinfo (method:password) may itself contain '/' or '@', so cut at the LAST '@'
                // before the path, then drop the path; QUrl::FullyDecoded would corrupt 0x80..0xFF.
                if (const auto at = rest.lastIndexOf(u'@'); at >= 0) rest = rest.mid(at + 1);
                if (const auto path = rest.indexOf(u'/'); path >= 0) rest.truncate(path);
                if (!rest.isEmpty()) return wsLike ? scheme + QStringLiteral("://") + rest : rest;
            }
        }

        // A YAML or JSON handshake config: server plus server_port (or port).
        static const QRegularExpression serverRe(QStringLiteral(R"((?m)^\s*["']?server["']?\s*[:=]\s*["']?([^\s"',}\]]+))"));
        static const QRegularExpression portRe(QStringLiteral(R"((?m)^\s*["']?(?:server_)?port["']?\s*[:=]\s*["']?(\d{1,5}))"));
        if (const auto match = serverRe.match(text); match.hasMatch()) {
            QString host = match.captured(1);
            QString port;
            if (const auto pm = portRe.match(text); pm.hasMatch()) port = pm.captured(1);
            return port.isEmpty() ? host : host + u':' + port;
        }

        // Outline SDK YAML: a websocket endpoint url (wss:// or ws://), reduced to scheme and host only:
        // userinfo, path, query and fragment are stripped so no secret leaks into the display.
        static const QRegularExpression wsUrlRe(QStringLiteral(R"((?m)^\s*["']?url["']?[ \t]*:[ \t]*["']?(wss?://)([^\s"',}\]]+))"));
        if (const auto match = wsUrlRe.match(text); match.hasMatch()) {
            const QString scheme = match.captured(1);
            QString rest = match.captured(2);
            if (const auto frag = rest.indexOf(u'#'); frag >= 0) rest.truncate(frag);
            if (const auto query = rest.indexOf(u'?'); query >= 0) rest.truncate(query);
            if (const auto path = rest.indexOf(u'/'); path >= 0) rest.truncate(path);
            if (const auto at = rest.lastIndexOf(u'@'); at >= 0) rest = rest.mid(at + 1);
            if (!rest.isEmpty()) return scheme + rest;
        }

        // Outline SDK YAML: a plain endpoint: host[:port].
        static const QRegularExpression endpointRe(QStringLiteral(R"((?m)^\s*["']?endpoint["']?[ \t]*:[ \t]*["']?([^\s"',}\]]+))"));
        if (const auto match = endpointRe.match(text); match.hasMatch()) return match.captured(1);

        // A bare host or host:port typed by hand.
        static const QRegularExpression bareRe(QStringLiteral(R"(^\[?[A-Za-z0-9._~%-]{1,253}\]?(?::\d{1,5})?$)"));
        if (bareRe.match(text).hasMatch()) return text;

        return QCoreApplication::translate("Validation", "SDK pipeline");
    }

    bool LooksLikeOutlineTransportDocument(const QString &text, QString *name) {
        QString sanitized = text.trimmed();
        if (sanitized.isEmpty() || sanitized.contains(QChar::Null)) return false;
        if (!sanitized.isEmpty() && sanitized.at(0).unicode() == 0xFEFF) sanitized.remove(0, 1);
        try {
            const std::string utf8 = sanitized.toStdString();
            const auto root = OutlineYamlNode::deserialize(utf8.data(), utf8.data() + utf8.size());
            if (!root.is_mapping()) return false;
            for (const auto &entry : root.as_map()) {
                if (!entry.first.is_string()) return false;
                const QString key = QString::fromStdString(entry.first.as_str());
                if (key == "proxies" || key == "outbounds" || key == "servers" || key == "type" || key == "protocol") return false;
            }
            int budget = 4096;
            bool badKey = false;
            bool exhausted = false;
            const OutlineYamlNode *transportNode = yamlLookup(root, QStringLiteral("transport"), 0, budget, &badKey, &exhausted);
            if (badKey || exhausted) return false;
            bool found = false;
            if (transportNode != nullptr && transportNode->is_string()) {
                found = !yamlText(*transportNode).trimmed().isEmpty();
            } else if (transportNode != nullptr && transportNode->is_mapping()) {
                const OutlineYamlNode *typeNode = yamlLookup(*transportNode, QStringLiteral("$type"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) return false;
                found = typeNode != nullptr && typeNode->is_string() && !yamlText(*typeNode).trimmed().isEmpty();
            } else if (transportNode == nullptr) {
                const OutlineYamlNode *typeNode = yamlLookup(root, QStringLiteral("$type"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) return false;
                found = typeNode != nullptr && typeNode->is_string() && !yamlText(*typeNode).trimmed().isEmpty();
            }
            if (found && name != nullptr) {
                const OutlineYamlNode *nameNode = yamlLookup(root, QStringLiteral("name"), 0, budget, &badKey, &exhausted);
                if (nameNode != nullptr && nameNode->is_string()) *name = yamlText(*nameNode).trimmed();
            }
            return found;
        } catch (...) {
            return false;
        }
    }

    namespace Checks {
        QString OutlinePassword(const QString &password) {
            return password.trimmed().isEmpty() ? Validation::Required(password) : QString();
        }

        QString OutlinePrefix(const QString &method, const QString &editText) {
            QByteArray parsed;
            QString error;
            if (!ParseOutlinePrefixFromEdit(editText, parsed, &error)) return error;
            // The cipher salt is the prefix itself: keep at least 4 bytes of random entropy.
            const int salt = OutlineCipherSaltSize(method);
            if (salt > 0 && !parsed.isEmpty() && parsed.size() > salt - 4)
                return QCoreApplication::translate("Validation", "The prefix is at most %1 bytes for %2 (4 bytes stay random salt), but it is %3.").arg(QString::number(salt - 4), method, QString::number(parsed.size()));
            return {};
        }

        QString OutlineTransportConfig(const QString &text) {
            const QString trimmed = text.trimmed();
            if (trimmed.isEmpty())
                return QCoreApplication::translate("Validation", "Outline transport mode needs a transport config.");
            const bool looksLikeStructured =
                trimmed.contains(u'\n') || trimmed.startsWith(u'{') ||
                trimmed.contains(QStringLiteral("transport:")) || trimmed.contains(QStringLiteral("$type:"));
            // yaml.v2 rejects NUL in the stored text, so reject it instead of stripping; only the BOM goes.
            QString sanitized = trimmed;
            if (sanitized.contains(QChar::Null)) return invalidYamlError();
            if (!sanitized.isEmpty() && sanitized.at(0).unicode() == 0xFEFF) sanitized.remove(0, 1);
            try {
                const std::string utf8 = sanitized.toStdString();
                const auto root = OutlineYamlNode::deserialize(utf8.data(), utf8.data() + utf8.size());
                if (!root.is_mapping()) {
                    return looksLikeStructured ? invalidYamlError() : validatePipeline(trimmed);
                }
                if (auto problem = yamlV11Problem(sanitized); !problem.isEmpty()) return problem;
                int budget = 4096;
                QString structError;
                if (!checkYamlStructure(root, 0, budget, &structError)) return structError;
                bool badKey = false;
                bool exhausted = false;
                const OutlineYamlNode *transportNode = yamlLookup(root, QStringLiteral("transport"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) return invalidYamlError();
                if (transportNode != nullptr) {
                    if (transportNode->is_string()) return validatePipeline(yamlText(*transportNode).trimmed());
                    if (transportNode->is_mapping()) return validateNode(*transportNode, true, budget).error;
                    return invalidNodeError();
                }
                const OutlineYamlNode *typeNode = yamlLookup(root, QStringLiteral("$type"), 0, budget, &badKey, &exhausted);
                if (badKey || exhausted) return invalidYamlError();
                if (typeNode != nullptr) return validateNode(root, true, budget).error;
                return QCoreApplication::translate("Validation", "The transport mapping requires a 'transport' or '$type' key.");
            } catch (...) {
                return looksLikeStructured ? invalidYamlError() : validatePipeline(trimmed);
            }
        }
    }

    QString outline::DisplayAddress() {
        return TransportActive() ? ExtractOutlineTransportSummary(transport_config) : outbound::DisplayAddress();
    }

    QString outline::DisplayType() {
        return QStringLiteral("Outline");
    }

    SecurityInfo outline::GetSecurity() {
        SecurityInfo info;
        info.label = QObject::tr("Encrypted");
        info.level = SecurityLevel::Secure;
        return info;
    }

    bool outline::ParseFromLink(const QString& link)
    {
        use_transport_config = false;
        transport_config.clear();
        prefix.clear();
        network.clear();

        // The raw query, split on '&' and '=' before any QUrl UTF-8 decoding, so the prefix bytes survive.
        const QString withoutFragment = SubStrBefore(link, "#");
        QString rawQuery;
        if (withoutFragment.contains(u'?')) rawQuery = SubStrAfter(withoutFragment, "?");

        QUrl url;
        std::optional<QPair<QString, QString>> legacyUserInfo;
        if (SubStrBefore(withoutFragment, "?").contains(u'@')) {
            // SIP002 direct form.
            url = QUrl(link);
        } else {
            // v2rayN format: base64 encoded full URL; Shadowrocket appends ?query to it, others /?query.
            QString body = SubStrAfter(withoutFragment, "://");
            QString linkQuery;
            if (const auto mark = body.indexOf(u'?'); mark >= 0) {
                linkQuery = body.mid(mark + 1);
                body.truncate(mark);
                if (body.endsWith(u'/')) body.chop(1);
            }
            QString linkN = outlineDecodeBase64(body);
            if (linkN.isEmpty()) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The link is neither ss://method:password@host:port nor valid base64."));
                return false;
            }
            // shadowsocks-android's legacy pattern: the method ends at the first ':' and the password at the last '@', unescaped.
            static const QRegularExpression legacyPattern(QRegularExpression::anchoredPattern(QStringLiteral("(.+?):(.*)@(.+?):(\\d+)")),
                                                          QRegularExpression::DotMatchesEverythingOption);
            if (const auto match = legacyPattern.match(linkN); match.hasMatch()) {
                legacyUserInfo = QPair<QString, QString>{match.captured(1), match.captured(2)};
                QString host = match.captured(3);
                if (host.contains(u':') && !host.startsWith(u'[')) host = u'[' + host + u']';
                linkN = host + u':' + match.captured(4);
            }
            // v2rayN base64 form: the decoded link can carry its own ?query, so prefix= survives byte-for-byte too.
            if (rawQuery.isEmpty() && linkN.contains(u'?')) rawQuery = SubStrAfter(linkN, "?");
            if (!linkQuery.isEmpty()) linkN += (linkN.contains(u'?') ? u'&' : u'?') + linkQuery;
            if (link.contains("#")) linkN += "#" + SubStrAfter(link, "#");
            url = QUrl("https://" + linkN);
        }
        if (!url.isValid()) return false;
        outbound::ParseFromLink(url.toString());

        // A percent-encoded method%3Apassword (SIP002 plain form) is split after decoding; base64 never holds a ':'.
        const auto [linkMethod, linkPassword] = legacyUserInfo ? *legacyUserInfo : UserInfoPair(url);
        if (!legacyUserInfo && linkPassword.isEmpty()) {
            // Traditional format: method:password base64 encoded in username.
            auto method_password = outlineDecodeBase64(url.userName());
            if (method_password.isEmpty()) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The method and password are not valid base64."));
                return false;
            }
            // Without the colon the decoded text may be the bare password, which Validate would echo as the method.
            if (!method_password.contains(':')) {
                ParseDiag::Error("userinfo", QCoreApplication::translate("Validation", "The decoded userinfo must be method:password, for example aes-256-gcm:secret."));
                return false;
            }
            method = SubStrBefore(method_password, ":");
            password = SubStrAfter(method_password, ":");
        } else {
            // 2022 format: method in username, password in password.
            method = linkMethod;
            password = linkPassword;
        }
        method = outlineMethodName(method);

        for (const QString &pair : rawQuery.split(u'&')) {
            const auto eq = pair.indexOf(u'=');
            if (eq < 0 || pair.left(eq) != "prefix") continue;
            prefix = DecodeOutlinePrefixPercent(pair.mid(eq + 1).toUtf8());
        }

        if (!outlineMethods.contains(method)) {
            ParseDiag::Error("method", QCoreApplication::translate("Validation", "Unknown Outline method \"%1\". Use chacha20-ietf-poly1305, aes-256-gcm, aes-128-gcm or aes-192-gcm.").arg(method), method);
            return false;
        }
        // The cipher salt is the prefix itself: keep at least 4 bytes of random entropy.
        if (const int salt = OutlineCipherSaltSize(method); salt > 0 && !prefix.isEmpty() && prefix.size() > salt - 4) {
            ParseDiag::Error("prefix", QCoreApplication::translate("Validation", "The prefix is at most %1 bytes for %2 (4 bytes stay random salt), but it is %3.").arg(QString::number(salt - 4), method, QString::number(prefix.size())), FormatOutlinePrefixForEdit(prefix));
            return false;
        }
        return !server.isEmpty();
    }

    bool outline::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "outline") return false;
        use_transport_config = false;
        transport_config.clear();
        prefix.clear();
        network.clear();
        outbound::ParseFromJson(object);
        if (object.contains("method")) method = object["method"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("prefix")) {
            QString error;
            const auto decoded = DecodeOutlinePrefixJson(object["prefix"].toString(), &error);
            if (!error.isEmpty()) ParseDiag::Error("prefix", error, object["prefix"].toString());
            prefix = decoded;
        }
        if (object.contains("network")) network = object["network"].toString();
        if (object.contains("transport_config")) transport_config = object["transport_config"].toString();
        if (object.contains("use_transport_config"))
            use_transport_config = object["use_transport_config"].toBool();
        else
            use_transport_config = !transport_config.trimmed().isEmpty();
        if (ParseDiag::Active()) method = outlineMethodName(method);
        return true;
    }

    bool outline::ParseFromOutlineJson(const QJsonObject &object)
    {
        if (object.isEmpty()) return false;
        use_transport_config = false;
        transport_config.clear();
        prefix.clear();
        network.clear();
        if (object.contains("transport")) {
            const auto value = object["transport"];
            if (value.isObject()) {
                transport_config = serializeJsonAsciiEscaped(value.toObject());
                use_transport_config = true;
            } else if (value.isString()) {
                transport_config = value.toString();
                use_transport_config = true;
            } else {
                ParseDiag::Error("transport", QCoreApplication::translate("Validation", "The transport is neither an object nor a string."));
                return false;
            }
        } else {
            // A bare Outline node such as "$type": "shadowsocks" is a transport config of its own.
            const auto typeValue = object.value("$type");
            if (typeValue.isString() && !typeValue.toString().trimmed().isEmpty()) {
                transport_config = serializeJsonAsciiEscaped(object);
                use_transport_config = true;
            }
        }
        if (object.contains("name")) name = object["name"].toString();
        if (object.contains("server")) server = toAceHost(object["server"].toString());
        if (object.contains("server_port")) {
            const auto portValue = object["server_port"];
            if (portValue.isString()) {
                // A string counts only as 1 to 5 ASCII digits in range; anything else stays 0.
                const auto text = portValue.toString();
                server_port = 0;
                if (!text.isEmpty() && text.size() <= 5) {
                    bool digits = true;
                    for (const QChar c : text) {
                        if (c < u'0' || c > u'9') {
                            digits = false;
                            break;
                        }
                    }
                    if (digits) {
                        const int port = text.toInt();
                        if (port >= 1 && port <= 65535) server_port = port;
                    }
                }
            } else {
                server_port = portValue.toInt();
            }
        }
        if (object.contains("method")) method = object["method"].toString();
        if (ParseDiag::Active()) method = outlineMethodName(method);
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("prefix")) {
            QString error;
            const auto decoded = DecodeOutlinePrefixJson(object["prefix"].toString(), &error);
            if (!error.isEmpty()) ParseDiag::Error("prefix", error, object["prefix"].toString());
            prefix = decoded;
        }
        return !server.isEmpty() || use_transport_config;
    }

    QString outline::ExportToLink()
    {
        if (TransportActive()) return {};
        const auto userInfo = (method + u':' + password).toUtf8()
                                     .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        QString host = server;
        if (host.contains(u':') && !host.startsWith(u'[')) host = u'[' + host + u']';
        QString link = QStringLiteral("ss://") + QString::fromLatin1(userInfo) + u'@' + host;
        if (server_port > 0) link += u':' + QString::number(server_port);
        link += QStringLiteral("/?outline=1");
        if (!prefix.isEmpty()) link += QStringLiteral("&prefix=") + QString::fromLatin1(EncodeOutlinePrefixPercent(prefix));
        if (!name.isEmpty()) link += u'#' + QString::fromLatin1(EncodeOutlinePrefixPercent(name.toUtf8()));
        return link;
    }

    QJsonObject outline::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "outline";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (use_transport_config || !transport_config.isEmpty()) object["use_transport_config"] = use_transport_config;
        if (!transport_config.isEmpty()) object["transport_config"] = transport_config;
        if (!method.isEmpty()) object["method"] = method;
        if (!password.isEmpty()) object["password"] = password;
        if (!prefix.isEmpty()) object["prefix"] = EncodeOutlinePrefixJson(prefix);
        if (!network.isEmpty()) object["network"] = network;
        return object;
    }

    QJsonObject outline::ExportIdentity()
    {
        if (TransportActive())
            return {{"type", QStringLiteral("outline")}, {"transport_config", transport_config.trimmed()}};
        QJsonObject object = outbound::ExportIdentity();
        object["type"] = QStringLiteral("outline");
        // The hex prefix distinguishes two subscriptions that share the same server:port.
        if (!prefix.isEmpty()) object["prefix"] = QString::fromLatin1(prefix.toHex());
        return object;
    }

    BuildResult outline::Build()
    {
        QJsonObject object;
        object["type"] = "outline";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (TransportActive()) {
            // The SDK pipeline dials on its own; the core only needs the transport config.
            // "network" lives on the Basic page only, so a stale Basic-mode value must not leak here.
            object.remove("server");
            object.remove("server_port");
            object["transport_config"] = transport_config;
            return {object, ""};
        }
        object["method"] = method;
        object["password"] = password;
        if (!prefix.isEmpty()) object["prefix"] = EncodeOutlinePrefixJson(prefix);
        if (!network.isEmpty()) object["network"] = network;
        return {object, ""};
    }

    void outline::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        if (TransportActive()) {
            if (auto message = Checks::OutlineTransportConfig(transport_config); !message.isEmpty())
                issues.append({Severity::Error, "transport_config", message});
        } else {
            if (auto message = Validation::OneOf(method, outlineMethods, Validation::Empty::Required); !message.isEmpty())
                issues.append({Severity::Error, "method", message, method});
            if (auto message = Checks::OutlinePassword(password); !message.isEmpty())
                issues.append({Severity::Error, "password", message});
            // The cipher salt is the prefix itself: keep at least 4 bytes of random entropy.
            if (const int salt = OutlineCipherSaltSize(method); salt > 0 && !prefix.isEmpty() && prefix.size() > salt - 4)
                issues.append({Severity::Error, "prefix", QCoreApplication::translate("Validation", "The prefix is at most %1 bytes for %2 (4 bytes stay random salt), but it is %3.").arg(QString::number(salt - 4), method, QString::number(prefix.size())), FormatOutlinePrefixForEdit(prefix)});
            // Build() ignores network in transport mode, so it is checked only in Basic mode.
            if (auto message = Validation::OneOf(network, outlineNetworks); !message.isEmpty())
                issues.append({Severity::Error, "network", message, network});
        }
    }
}
