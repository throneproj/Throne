#include "include/configs/outbounds/mieru.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSet>
#include <QUrlQuery>
#include <include/global/Utils.hpp>

#include "include/configs/ParseDiagnostics.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace {
        QJsonArray splitServerPorts(const QString& raw) {
            QJsonArray arr;
            for (auto part : raw.split(',', Qt::SkipEmptyParts)) {
                part = part.trimmed();
                if (!part.isEmpty()) arr.append(part);
            }
            return arr;
        }

        // The core also accepts the protobuf's MULTIPLEXING_DEFAULT.
        const QStringList &mieruMultiplexingLevels() {
            static const QStringList levels = mieruMultiplexing + QStringList{"MULTIPLEXING_DEFAULT"};
            return levels;
        }

        const QStringList &mieruHandshakeLevels() {
            static const QStringList levels = mieruHandshakeModes + QStringList{"HANDSHAKE_DEFAULT"};
            return levels;
        }

        void mieruImportTuning(QString& multiplexing, QString& handshakeMode, QString& trafficPattern) {
            multiplexing = multiplexing.trimmed().toUpper();
            // Husi writes MEDIUM for mieru's MIDDLE.
            if (multiplexing == "MULTIPLEXING_MEDIUM") multiplexing = "MULTIPLEXING_MIDDLE";
            handshakeMode = handshakeMode.trimmed().toUpper();
            trafficPattern = trafficPattern.trimmed();
            if (!AcceptOptional("multiplexing", Validation::OneOf(multiplexing, mieruMultiplexingLevels()), multiplexing)) multiplexing.clear();
            if (!AcceptOptional("handshake_mode", Validation::OneOf(handshakeMode, mieruHandshakeLevels()), handshakeMode)) handshakeMode.clear();
            if (Validation::Base64(trafficPattern).isEmpty()) {
                while (trafficPattern.size() % 4) trafficPattern += u'=';
            }
            if (!AcceptOptional("traffic_pattern", Checks::MieruTrafficPattern(trafficPattern))) trafficPattern.clear();
        }

        void mieruImportMtu(const QString& raw, int& mtu) {
            const auto text = raw.trimmed();
            if (AcceptOptional("mtu", Checks::MieruMtu(text), text)) mtu = text.toInt();
        }

        // validateMieruOptions: both ends within 1-65535, begin <= end.
        QString mieruPortRange(const QString &item) {
            Validation::PortRangeStyle style{Validation::RangeSep::Dash};
            style.checkOrder = false;
            if (auto message = Validation::PortRange(item, style); !message.isEmpty()) return message;
            const QStringList sides = item.trimmed().split(u'-');
            const int begin = sides[0].toInt(), end = sides[1].toInt();
            if (begin == 0 || end == 0) return QCoreApplication::translate("Validation", "Ports must be from 1 to 65535.");
            if (begin > end)
                return QCoreApplication::translate("Validation", "The range starts after it ends; write it as %1-%2.").arg(QString::number(end), QString::number(begin));
            return {};
        }

        QString mieruPortOrRange(const QString &port) {
            return port.contains(u'-') ? mieruPortRange(port) : Validation::Port(port);
        }

        QString mieruBindingItem(const QString &item) {
            const auto [port, protocol] = MieruSplitBinding(item);
            if (!protocol.isEmpty() && !mieruTransports.contains(protocol))
                return QCoreApplication::translate("Validation", "Write /TCP or /UDP after the port.");
            return mieruPortOrRange(port);
        }

        QJsonArray mieruBindingsJson(const QString& text) {
            QJsonArray array;
            for (const auto& item : Validation::Items(text, Validation::Split::Comma)) {
                const auto [port, protocol] = MieruSplitBinding(item);
                QJsonObject binding;
                if (port.contains(u'-')) binding["port_range"] = port;
                else binding["port"] = port.toInt();
                if (!protocol.isEmpty()) binding["transport"] = protocol;
                array.append(binding);
            }
            return array;
        }

        QStringList mieruBindingsFromJson(const QJsonArray& array) {
            QStringList items;
            for (const auto& value : array) {
                const auto binding = value.toObject();
                const auto range = binding["port_range"].toString().trimmed();
                QString item = range.isEmpty() ? QString::number(binding["port"].toInt()) : range;
                if (const auto protocol = binding["transport"].toString().trimmed(); !protocol.isEmpty()) item += u'/' + protocol;
                items << item;
            }
            return items;
        }

        struct MieruPort {
            QString port;
            QString protocol;
        };

        // A link without a #name takes mieru's profile name, unless it is the stock "default".
        void mieruProfileName(mieru& bean, const QString& profile) {
            if (bean.name.isEmpty() && profile.trimmed() != "default") bean.name = profile.trimmed();
        }

        // The first port's protocol becomes transport. As in the editor, plain ranges go to server_ports and any other extra port to port_bindings.
        void mieruAssignPorts(mieru& bean, const QList<MieruPort>& ports) {
            if (!ports.isEmpty() && !ports.first().protocol.isEmpty()) bean.transport = ports.first().protocol;
            QStringList ranges, bindings;
            bean.server_port = 0;
            for (const auto& [port, given] : ports) {
                const auto protocol = given.isEmpty() ? bean.transport : given;
                if (!AcceptOptional("port", mieruPortOrRange(port), port)) continue;
                if (protocol != bean.transport) {
                    if (AcceptOptional("protocol", Validation::OneOf(protocol, mieruTransports), protocol)) bindings << port + u'/' + protocol;
                } else if (port.contains(u'-')) {
                    ranges << port;
                } else if (bean.server_port == 0) {
                    bean.server_port = port.toInt();
                } else {
                    bindings << port;
                }
            }
            bean.server_ports = ranges.join(",");
            bean.port_bindings = bindings.join(",");
        }

        // The protobuf wire format, enough to read mieru's exported ClientConfig.
        struct ProtoField {
            quint64 number = 0;
            int wire = 0;
            quint64 varint = 0;
            QByteArray bytes;
            // The field's encoded span, key included, within the message.
            qsizetype begin = 0;
            qsizetype end = 0;
        };

        bool readProtoVarint(const QByteArray& data, qsizetype& pos, quint64& value) {
            value = 0;
            for (int shift = 0; shift < 64; shift += 7) {
                if (pos >= data.size()) return false;
                const auto byte = static_cast<quint8>(data[pos++]);
                value |= static_cast<quint64>(byte & 0x7f) << shift;
                if (!(byte & 0x80)) return true;
            }
            return false;
        }

        // Calls visit(field) for each field of a message; false when the message is malformed or visit refuses a field.
        template <typename Visit>
        bool forEachProtoField(const QByteArray& data, Visit&& visit) {
            qsizetype pos = 0;
            while (pos < data.size()) {
                ProtoField field;
                field.begin = pos;
                quint64 key = 0;
                if (!readProtoVarint(data, pos, key)) return false;
                field.number = key >> 3;
                field.wire = static_cast<int>(key & 7);
                switch (field.wire) {
                    case 0:
                        if (!readProtoVarint(data, pos, field.varint)) return false;
                        break;
                    case 1:
                    case 5: {
                        const qsizetype size = field.wire == 1 ? 8 : 4;
                        if (data.size() - pos < size) return false;
                        pos += size;
                        break;
                    }
                    case 2: {
                        quint64 length = 0;
                        if (!readProtoVarint(data, pos, length) || length > static_cast<quint64>(data.size() - pos)) return false;
                        field.bytes = data.mid(pos, static_cast<qsizetype>(length));
                        pos += static_cast<qsizetype>(length);
                        break;
                    }
                    default: return false;
                }
                field.end = pos;
                if (!visit(field)) return false;
            }
            return true;
        }

        QString protoEnumName(quint64 value, const QStringList& names) {
            return value < static_cast<quint64>(names.size()) ? names[static_cast<qsizetype>(value)] : QString::number(value);
        }

        // "mieru export config": mieru://<base64 ClientConfig>, appctl/proto/clientcfg.proto and base.proto.
        bool parseMieruConfigLink(mieru& bean, const QString& link) {
            const auto hash = link.indexOf(u'#');
            if (hash >= 0) bean.name = PercentDecodeLenient(link.mid(hash + 1)).trimmed();
            auto encoded = PercentDecodeLenient(link.mid(8, hash < 0 ? -1 : hash - 8)).trimmed().toLatin1();
            while (encoded.size() % 4) encoded += '=';
            const auto alphabet = encoded.contains('-') || encoded.contains('_') ? QByteArray::Base64UrlEncoding : QByteArray::Base64Encoding;
            const auto decoded = QByteArray::fromBase64Encoding(encoded, alphabet | QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) return false;

            QList<QByteArray> profiles;
            QString active;
            const bool config = forEachProtoField(*decoded, [&](const ProtoField& f) {
                if (f.number == 1 && f.wire == 2) profiles << f.bytes;
                else if (f.number == 2 && f.wire == 2) active = QString::fromUtf8(f.bytes);
                return true;
            });
            if (!config || profiles.isEmpty()) return false;

            const auto profileName = [](const QByteArray& profile) {
                QString name;
                forEachProtoField(profile, [&name](const ProtoField& f) {
                    if (f.number == 1 && f.wire == 2) name = QString::fromUtf8(f.bytes);
                    return true;
                });
                return name;
            };
            QByteArray chosen = profiles.first();
            for (const auto& profile : profiles) {
                if (!active.isEmpty() && profileName(profile) == active) chosen = profile;
            }
            if (profiles.size() > 1) {
                ParseDiag::Warn("profiles", QCoreApplication::translate("Validation", "The configuration has %n more profile(s); only the active one was imported.", nullptr, static_cast<int>(profiles.size() - 1)));
            }

            QList<QByteArray> servers;
            bool dialer = false, hashed = false;
            const bool profileOk = forEachProtoField(chosen, [&](const ProtoField& f) {
                switch (f.number) {
                    case 1: mieruProfileName(bean, QString::fromUtf8(f.bytes)); break;
                    case 2:
                        return forEachProtoField(f.bytes, [&](const ProtoField& user) {
                            if (user.number == 1 && user.wire == 2) bean.username = QString::fromUtf8(user.bytes);
                            else if (user.number == 2 && user.wire == 2) bean.password = QString::fromUtf8(user.bytes);
                            else if (user.number == 3 && user.wire == 2) hashed = !user.bytes.isEmpty();
                            return true;
                        });
                    case 3: servers << f.bytes; break;
                    case 4: mieruImportMtu(QString::number(static_cast<qint32>(f.varint)), bean.mtu); break;
                    case 5:
                        return forEachProtoField(f.bytes, [&bean](const ProtoField& level) {
                            if (level.number == 1 && level.wire == 0) bean.multiplexing = protoEnumName(level.varint, mieruMultiplexing);
                            return true;
                        });
                    case 6: bean.handshake_mode = protoEnumName(f.varint, mieruHandshakeModes); break;
                    // Kept as the same protobuf bytes, which is what the outbound's traffic_pattern holds.
                    case 7: bean.traffic_pattern = QString::fromLatin1(f.bytes.toBase64()); break;
                    case 8: dialer = true; break;
                    default: break;
                }
                return true;
            });
            if (!profileOk || servers.isEmpty()) return false;
            if (bean.password.isEmpty() && hashed) {
                ParseDiag::Error("password", QCoreApplication::translate("Validation", "The configuration holds only a hashed password; Throne needs the password itself."));
                return false;
            }
            if (servers.size() > 1) {
                ParseDiag::Warn("servers", QCoreApplication::translate("Validation", "The profile lists %n more server(s); only the first one was imported.", nullptr, static_cast<int>(servers.size() - 1)));
            }
            if (dialer) {
                ParseDiag::Warn("dialer", QCoreApplication::translate("Validation", "The SOCKS5 dialer was not imported; chain a SOCKS5 profile in front instead."));
            }

            QString ip, domain;
            QList<MieruPort> ports;
            const bool serverOk = forEachProtoField(servers.first(), [&](const ProtoField& f) {
                if (f.number == 1 && f.wire == 2) ip = QString::fromUtf8(f.bytes);
                else if (f.number == 2 && f.wire == 2) domain = QString::fromUtf8(f.bytes);
                else if (f.number == 3 && f.wire == 2) {
                    MieruPort port;
                    const bool bindingOk = forEachProtoField(f.bytes, [&port](const ProtoField& b) {
                        if (b.number == 1 && b.wire == 0) port.port = QString::number(static_cast<qint32>(b.varint));
                        else if (b.number == 2 && b.wire == 0) port.protocol = protoEnumName(b.varint, {"UNKNOWN_TRANSPORT_PROTOCOL", "UDP", "TCP"});
                        else if (b.number == 3 && b.wire == 2) port.port = QString::fromUtf8(b.bytes).trimmed();
                        return true;
                    });
                    if (!bindingOk) return false;
                    ports << port;
                }
                return true;
            });
            if (!serverOk) return false;
            // mieru ignores ipAddress when domainName is set.
            bean.server = domain.isEmpty() ? ip.trimmed() : toAceHost(domain.trimmed());
            mieruAssignPorts(bean, ports);
            mieruImportTuning(bean.multiplexing, bean.handshake_mode, bean.traffic_pattern);
            return true;
        }
    }

    QString MieruMergeTrafficPattern(const QString &pattern, const QString &preset) {
        const auto add = QByteArray::fromBase64Encoding(preset.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!add) return pattern;
        QSet<quint64> replaced;
        forEachProtoField(*add, [&replaced](const ProtoField& f) {
            replaced.insert(f.number);
            return true;
        });
        // Copying the kept fields' encoded spans yields a valid message, and appending the preset sets its fields.
        QByteArray merged;
        if (const auto current = QByteArray::fromBase64Encoding(pattern.trimmed().toLatin1(), QByteArray::AbortOnBase64DecodingErrors)) {
            const QByteArray& data = *current;
            const bool ok = forEachProtoField(data, [&](const ProtoField& f) {
                if (!replaced.contains(f.number)) merged += data.mid(f.begin, f.end - f.begin);
                return true;
            });
            if (!ok) merged.clear();
        }
        merged += *add;
        return QString::fromLatin1(merged.toBase64());
    }

    QPair<QString, QString> MieruSplitBinding(const QString &item) {
        const auto slash = item.indexOf(u'/');
        if (slash < 0) return {item.trimmed(), {}};
        return {item.left(slash).trimmed(), item.mid(slash + 1).trimmed().toUpper()};
    }

    namespace Checks {
        QString MieruServerPorts(const QString &ports) {
            return Validation::EachItem(ports, Validation::Split::Comma, mieruPortRange);
        }

        QString MieruPortBindings(const QString &bindings) {
            return Validation::EachItem(bindings, Validation::Split::Comma, mieruBindingItem);
        }

        QString MieruTrafficPattern(const QString &pattern) {
            if (auto message = Validation::Base64(pattern); !message.isEmpty()) return message;
            if (pattern.trimmed().size() % 4 == 0) return {};
            return QCoreApplication::translate("Validation", "The = padding at the end is missing; copy the whole pattern.");
        }

        QString MieruMtu(const QString &mtu) {
            if (mtu.trimmed() == "0") return {};
            return Validation::Int(mtu, 1280, 1500);
        }
    }

    bool mieru::ParseFromLink(const QString& link)
    {
        // Base64 has no '@', and the simple form always carries a user.
        if (link.startsWith("mieru://", Qt::CaseInsensitive) && !link.section(u'#', 0, 0).contains(u'@')) return parseMieruConfigLink(*this, link);
        auto url = QUrl(link);
        if (!url.isValid() || url.host().isEmpty()) return false;
        auto query = QUrlQuery(url.query());

        outbound::ParseFromLink(link);
        username = url.userName();
        password = url.password();

        // mieru form-encodes its query, so a space in the profile name arrives as '+'.
        mieruProfileName(*this, PercentDecodeLenient(query.queryItemValue("profile", QUrl::FullyEncoded).replace(u'+', u' ')));
        // The n-th port pairs with the n-th protocol.
        const auto protocols = query.allQueryItemValues("protocol", QUrl::FullyDecoded);
        QList<MieruPort> ports;
        const auto portItems = query.allQueryItemValues("port", QUrl::FullyDecoded);
        for (qsizetype i = 0; i < portItems.size(); ++i) {
            if (const auto port = portItems[i].trimmed(); !port.isEmpty()) ports << MieruPort{port, protocols.value(i).trimmed().toUpper()};
        }
        // Husi writes its one port in the authority and no port items.
        if (ports.isEmpty() && server_port > 0) ports << MieruPort{QString::number(server_port), protocols.value(0).trimmed().toUpper()};
        mieruAssignPorts(*this, ports);

        if (query.hasQueryItem("multiplexing")) multiplexing = query.queryItemValue("multiplexing", QUrl::FullyDecoded);
        if (query.hasQueryItem("handshake-mode")) handshake_mode = query.queryItemValue("handshake-mode", QUrl::FullyDecoded);
        if (query.hasQueryItem("mtu")) mieruImportMtu(query.queryItemValue("mtu", QUrl::FullyDecoded), mtu);
        // mieru percent-encodes the base64 '+' and '/', which only FullyDecoded turns back.
        if (query.hasQueryItem("traffic-pattern")) traffic_pattern = query.queryItemValue("traffic-pattern", QUrl::FullyDecoded);
        mieruImportTuning(multiplexing, handshake_mode, traffic_pattern);

        return true;
    }

    bool mieru::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "mieru") return false;
        outbound::ParseFromJson(object);
        if (object.contains("transport")) transport = object["transport"].toString();
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("multiplexing")) multiplexing = object["multiplexing"].toString();
        if (object.contains("handshake_mode")) handshake_mode = object["handshake_mode"].toString();
        if (object.contains("mtu")) mtu = object["mtu"].toInt();
        if (object.contains("traffic_pattern")) traffic_pattern = object["traffic_pattern"].toString();
        if (object.contains("server_ports")) {
            // sing-box also takes a single range as a plain string.
            if (const auto value = object["server_ports"]; value.isString()) {
                server_ports = value.toString().trimmed();
            } else {
                QStringList ports;
                for (const auto& v : value.toArray()) ports << v.toString().trimmed();
                server_ports = ports.join(",");
            }
        }
        if (object.contains("port_bindings")) port_bindings = mieruBindingsFromJson(object["port_bindings"].toArray()).join(",");
        if (ParseDiag::Active()) {
            transport = transport.trimmed().toUpper();
            mieruImportTuning(multiplexing, handshake_mode, traffic_pattern);
            if (!AcceptOptional("mtu", Checks::MieruMtu(QString::number(mtu)), QString::number(mtu))) mtu = 0;
            QStringList bindings;
            for (const auto& item : Validation::Items(port_bindings, Validation::Split::Comma)) {
                if (AcceptOptional("port_bindings", mieruBindingItem(item), item)) bindings << item;
            }
            port_bindings = bindings.join(",");
        }
        return true;
    }

    bool mieru::ParseFromClash(const clash::Proxies& object)
    {
        if (object.type != "mieru") return false;
        outbound::ParseFromClash(object);
        username = QString::fromStdString(object.username);
        password = QString::fromStdString(object.password);
        // mihomo takes a port or a port-range; the core takes both.
        if (const auto range = QString::fromStdString(object.port_range).trimmed(); !range.isEmpty() && AcceptOptional("port-range", mieruPortRange(range), range)) {
            server_ports = range;
        }
        if (!object.transport.empty()) transport = QString::fromStdString(object.transport).trimmed().toUpper();
        multiplexing = QString::fromStdString(object.multiplexing);
        handshake_mode = QString::fromStdString(object.handshake_mode);
        traffic_pattern = QString::fromStdString(object.traffic_pattern);
        mieruImportTuning(multiplexing, handshake_mode, traffic_pattern);
        return true;
    }

    QString mieru::ExportToLink()
    {
        // mieru carries no authority port: every port is a repeated "port" item paired with a "protocol".
        QUrl url;
        QUrlQuery query;
        url.setScheme("mierus");
        url.setUserName(username);
        url.setPassword(password);
        url.setHost(server);
        if (!name.isEmpty()) url.setFragment(name, QUrl::DecodedMode);

        // mieru requires a profile name; we don't model one, so use "default".
        query.addQueryItem("profile", "default");

        const auto protocol = transport.isEmpty() ? QStringLiteral("TCP") : transport.toUpper();
        const auto addPort = [&](const QString& port, const QString& own = {}) {
            query.addQueryItem("port", queryText(port));
            query.addQueryItem("protocol", queryText(own.isEmpty() ? protocol : own));
        };
        if (server_port > 0) addPort(QString::number(server_port));
        for (const auto& range : Validation::Items(server_ports, Validation::Split::Comma)) addPort(range);
        for (const auto& binding : Validation::Items(port_bindings, Validation::Split::Comma)) {
            const auto [port, own] = MieruSplitBinding(binding);
            addPort(port, own);
        }

        if (mtu > 0) query.addQueryItem("mtu", QString::number(mtu));
        if (!multiplexing.isEmpty()) query.addQueryItem("multiplexing", queryText(multiplexing));
        if (!handshake_mode.isEmpty()) query.addQueryItem("handshake-mode", queryText(handshake_mode));
        if (!traffic_pattern.isEmpty()) query.addQueryItem("traffic-pattern", queryText(traffic_pattern));

        mergeUrlQuery(query, outbound::ExportToLink());

        if (!query.isEmpty()) url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    }

    QJsonObject mieru::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "mieru";
        mergeJsonObjects(object, outbound::ExportToJson());
        object["transport"] = transport.isEmpty() ? QString("TCP") : transport;
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!multiplexing.isEmpty()) object["multiplexing"] = multiplexing;
        if (!handshake_mode.isEmpty()) object["handshake_mode"] = handshake_mode;
        if (mtu != 0) object["mtu"] = mtu;
        if (!traffic_pattern.isEmpty()) object["traffic_pattern"] = traffic_pattern;
        auto ports = splitServerPorts(server_ports);
        if (!ports.isEmpty()) object["server_ports"] = ports;
        if (auto bindings = mieruBindingsJson(port_bindings); !bindings.isEmpty()) object["port_bindings"] = bindings;
        return object;
    }

    BuildResult mieru::Build()
    {
        QJsonObject object;
        object["type"] = "mieru";
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        object["transport"] = transport.isEmpty() ? QString("TCP") : transport;
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        if (!multiplexing.isEmpty()) object["multiplexing"] = multiplexing;
        if (!handshake_mode.isEmpty()) object["handshake_mode"] = handshake_mode;
        if (mtu > 0) object["mtu"] = mtu;
        if (!traffic_pattern.isEmpty()) object["traffic_pattern"] = traffic_pattern;
        auto ports = splitServerPorts(server_ports);
        if (!ports.isEmpty()) object["server_ports"] = ports;
        if (auto bindings = mieruBindingsJson(port_bindings); !bindings.isEmpty()) object["port_bindings"] = bindings;
        return {object, ""};
    }

    QString mieru::DisplayType()
    {
        return "Mieru";
    }

    bool mieru::ServerPortOptional()
    {
        return !splitServerPorts(server_ports).isEmpty() || !Validation::Items(port_bindings, Validation::Split::Comma).isEmpty();
    }

    void mieru::Validate(Validation::Issues &issues)
    {
        outbound::Validate(issues);
        using Validation::Severity;
        if (auto message = Validation::Required(username); !message.isEmpty()) issues.append({Severity::Error, "username", message});
        if (auto message = Validation::Required(password); !message.isEmpty()) issues.append({Severity::Error, "password", message});
        if (auto message = Validation::OneOf(transport, mieruTransports); !message.isEmpty()) issues.append({Severity::Error, "transport", message, transport});
        if (auto message = Validation::OneOf(multiplexing, mieruMultiplexingLevels()); !message.isEmpty())
            issues.append({Severity::Error, "multiplexing", message, multiplexing});
        if (auto message = Validation::OneOf(handshake_mode, mieruHandshakeLevels()); !message.isEmpty())
            issues.append({Severity::Error, "handshake_mode", message, handshake_mode});
        if (auto message = Checks::MieruMtu(QString::number(mtu)); !message.isEmpty())
            issues.append({Severity::Error, "mtu", message, QString::number(mtu)});
        if (auto message = Checks::MieruServerPorts(server_ports); !message.isEmpty()) issues.append({Severity::Error, "server_ports", message, server_ports});
        if (auto message = Checks::MieruPortBindings(port_bindings); !message.isEmpty()) issues.append({Severity::Error, "port_bindings", message, port_bindings});
        if (auto message = Checks::MieruTrafficPattern(traffic_pattern); !message.isEmpty()) issues.append({Severity::Error, "traffic_pattern", message});
    }

    SecurityInfo mieru::GetSecurity()
    {
        return {QObject::tr("Encrypted"), {}, SecurityLevel::Secure};
    }
}
