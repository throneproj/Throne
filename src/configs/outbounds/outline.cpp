#include "include/configs/outbounds/outline.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QUrl>
#include <optional>

#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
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
            return text.trimmed().isEmpty()
                       ? QCoreApplication::translate("Validation", "Outline transport mode needs a transport config.")
                       : QString();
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
        }
        if (object.contains("name")) name = object["name"].toString();
        if (object.contains("server")) server = object["server"].toString();
        if (object.contains("server_port")) server_port = object["server_port"].toInt();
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
            if (transport_config.trimmed().isEmpty())
                issues.append({Severity::Error, "transport_config", QCoreApplication::translate("Validation", "Outline transport mode needs a transport config.")});
        } else {
            if (auto message = Validation::OneOf(method, outlineMethods, Validation::Empty::Required); !message.isEmpty())
                issues.append({Severity::Error, "method", message, method});
            if (auto message = Checks::OutlinePassword(password); !message.isEmpty())
                issues.append({Severity::Error, "password", message});
            // The cipher salt is the prefix itself: keep at least 4 bytes of random entropy.
            if (const int salt = OutlineCipherSaltSize(method); salt > 0 && !prefix.isEmpty() && prefix.size() > salt - 4)
                issues.append({Severity::Error, "prefix", QCoreApplication::translate("Validation", "The prefix is at most %1 bytes for %2 (4 bytes stay random salt), but it is %3.").arg(QString::number(salt - 4), method, QString::number(prefix.size())), FormatOutlinePrefixForEdit(prefix)});
        }
        if (auto message = Validation::OneOf(network, outlineNetworks); !message.isEmpty())
            issues.append({Severity::Error, "network", message, network});
    }
}
