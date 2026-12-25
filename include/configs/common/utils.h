#pragma once
#include <QJsonObject>
#include <QJsonValue>
#include <QUrlQuery>

#include <climits>
#include <optional>

#include "include/global/Validation.hpp"

namespace clash { struct Proxies; }

namespace Configs
{
    // The only header Xray sends ws early data in; sing-box and mihomo can also send it in another one or in the path.
    inline constexpr QLatin1String kXrayEarlyDataHeader("Sec-WebSocket-Protocol");

    // Import gate for an optional value: a non-empty rule message is reported as ignored and the value is not kept.
    bool AcceptOptional(const QString& field, const QString& message, const QString& value = {});

    // The same for readers that also load stored profiles, which keep every value.
    bool KeepOnImport(const QString& field, const QString& value, const Validation::Rule& rule);

    // The trimmed items KeepOnImport keeps, without empty ones.
    QStringList KeepItemsOnImport(const QString& field, const QStringList& items, const Validation::Rule& rule);

    // Reads a trimmed value through KeepOnImport; without the key, target stays as it is. parent, as in "tls.", is for the report.
    void ReadChecked(const QUrlQuery& query, const QString& key, QString& target, const Validation::Rule& rule);
    void ReadChecked(const QJsonObject& object, const QString& key, QString& target, const Validation::Rule& rule, const QString& parent = {});
    void ReadChecked(const QJsonObject& object, const QString& key, int& target, const Validation::Rule& rule, const QString& parent = {});

    // A whole number in [min, max]; anything else leaves target unchanged and is reported.
    void ReadQueryInt(const QUrlQuery& query, const QString& key, int& target, int min = 0, int max = INT_MAX);

    // A switch as links write it: 1, true, yes or on, and 0, false, no or off, in any letter case; nullopt for other text.
    std::optional<bool> LinkSwitch(const QString& value);

    bool IsLinkFlagOn(const QString& value);

    // Leaves target unchanged and returns false when the link lacks the key; other text than a switch means off.
    bool ReadQueryFlag(const QUrlQuery& query, const QString& key, bool& target);

    // uot is a switch or the version of UDP over TCP.
    void ReadLinkUdpOverTcp(const QUrlQuery& query, bool& enabled);

    // What a link says about TLS: security is tls, reality or none, else the link's own text. In a link without security,
    // an sni means tls, an sni with a pbk reality, and neither leaves it empty.
    struct LinkSecurity {
        QString security;
        QString serverName;

        // An sni also turns TLS on beside an unknown security.
        bool EnablesTls() const { return security == "tls" || security == "reality" || (security != "none" && !serverName.isEmpty()); }
    };

    LinkSecurity ReadLinkSecurity(const QUrlQuery& query);

    // Links carry headers as name|value|name|value.
    QStringList ReadLinkHeaders(const QUrlQuery& query);

    // The link's fm or finalmask object in Xray's current spelling; empty when missing or unusable, which is reported.
    QJsonObject ReadLinkFinalmask(const QUrlQuery& query);

    // sing-box Listable values: one string or an array of strings, without blank ones unless their place matters (keepBlank);
    // other JSON types are reported and skipped.
    QStringList JsonStringList(const QJsonValue& value, const QString& field, bool keepBlank = false);

    // The same for PEM and other text the editors keep one line per item: trimmed lines, without empty ones.
    QStringList JsonLines(const QJsonValue& value, const QString& field);

    // A sing-box network (tcp, udp, or a list of them): both, or an unknown one, which is reported, make the empty default.
    QString ImportOutboundNetwork(const QJsonValue& value);

    // udp_over_tcp is a bool or {enabled, version}; the core knows versions 1 and 2.
    void ReadUdpOverTcp(const QJsonValue& value, bool& enabled, int& version);

    // Throne's own links write none for the empty encoding.
    QString ImportPacketEncoding(const QString& raw);

    // Bare IPs get /32 or /128, as the core needs a prefix; an import drops what is still none.
    QStringList HostPrefixed(const QStringList& addresses);

    // The tag of a sing-box outbound reference: a string, or an object with a tag and parameters.
    QString OutboundReferenceTag(const QJsonValue& value);

    // Builds up to 1.3.2 saved translated combo labels ("BBR v2", "нативный", #1943); maps one back to its identifier, else returns it trimmed.
    QString LegacyComboValue(const QString& value, const QStringList& identifiers);

    namespace Checks {
        // The editors' header text: Name=value pairs separated by spaces, values optionally quoted.
        QString HeaderPairs(const QString& text);

        // An HTTP Host header: host[:port], comma separated when allowList.
        QString HostHeader(const QString& text, bool allowList);

        // An SNI: a domain name or IP address, without a scheme or port.
        QString ServerName(const QString& text);
    }

    // Xray's rule for a ws or httpupgrade path: the first ed item is the early data length, and the path is sent without any ed item.
    // False, with nothing changed, when there is none or the first is empty.
    bool TakePathEarlyData(QString& path, int& length);

    // Moves a Host header into an empty host field, the exact name before other letter case; a field with a value outranks it.
    void MoveHostHeader(QStringList& headers, QString& host);

    // The headers and Host of a node's ws-opts.
    void ReadClashWsHeaders(const clash::Proxies& object, QStringList& headers, QString& host);

    // The network of a node; one that names none gets the one whose options it holds.
    QString ClashNetwork(const clash::Proxies& object);

    // The TLS name of a node, as mihomo picks it; ws: the node runs over WebSocket.
    QString ClashTlsName(const clash::Proxies& object, bool ws);

    void mergeUrlQuery(QUrlQuery& baseQuery, const QString& strQuery);

    // Readings of a JSON query value, likeliest first; spaceFirst breaks the tie for a bare '+' with neither %20 nor %2B.
    QStringList queryValueDecodings(const QUrlQuery& query, const QString& key, bool spaceFirst);

    // A value for QUrlQuery::addQueryItem that keeps its '%' and '+': form decoders read a bare '+' as a space.
    QString queryLiteral(QString value);

    // A stored value for QUrlQuery::addQueryItem, kept as plain text: '%' is escaped so QUrlQuery does not read %HH in it.
    // '+' stays literal: released versions read most keys PrettyDecoded, which keeps %2B as is.
    QString queryText(QString value);

    // The user name and password of an "id:secret" user-info; a percent-encoded ':' (#91) is split after decoding.
    QPair<QString, QString> UserInfoPair(const QUrl& url);

    // Decodes %HH only with two hex digits and keeps any other '%'; QUrl::fromPercentEncoding eats "%" plus any two characters.
    QString PercentDecodeLenient(const QString& text);

    // Go's net/url splits the user-info at the last '@', QUrl at the first: escapes every '@' before the last one.
    QString EscapeUserInfoAts(const QString& link);

    // Makes QUrl refuse what Go refuses in a link's authority: a port of more than five digits after its leading zeros,
    // which QUrl wraps (:4294967739 becomes 443), and an IPvFuture host ([v1.x]), which no core dials.
    QString StrictLinkAuthority(const QString& link);

    void mergeJsonObjects(QJsonObject& baseObject, const QJsonObject& obj);

    QStringList jsonObjectToQStringList(const QJsonObject& obj);

    QJsonObject qStringListToJsonObject(const QStringList& list);

    // What the choice between sing-box and Xray VLESS reads, from a link or any other import format.
    struct VlessTraits {
        // An XrayNetworks name, else the format's own spelling; empty for the default.
        QString transport;
        bool reality = false;
        // Carries a value only Xray runs.
        bool xrayOnly = false;
        bool rawHttpOverTls = false;
    };

    bool useXrayVless(const VlessTraits& traits);

    bool useXrayVless(const QString& link);

    // The finalmask layer Xray would apply to the link's traffic; Quic also reads quicParams.
    enum class XrayOnlyLinkLayer { Tcp, Udp, Quic };

    // For a link sing-box runs: warns for each Xray-only key it drops (fm/finalmask masks on this layer, quicParams, vcn)
    // and reports an error, returning false, for a mask the server needs. Names in handled (mask types, "quicParams",
    // "vcn") are skipped: the caller maps them itself, reading their settings from parsed, the upgraded fm object.
    bool ReportXrayOnlyLinkKeys(const QUrlQuery& query, XrayOnlyLinkLayer layer, const QStringList& handled = {},
                                QJsonObject* parsed = nullptr);

    // Trimmed, and an internationalized name in the ASCII form the cores need.
    QString toAceHost(const QString& text);

    // The TLS name a Host value gives: its first host without the port, empty unless that is a domain name.
    QString TlsNameFromHost(const QString& host);

    // The TLS name a share link without one takes from its host; empty also when the server address is that name already.
    // ipServerOnly: a link format whose missing name means the server address, so only an IP address gives way.
    QString LinkTlsName(const QString& server, const QString& host, bool ipServerOnly);

    // Xray's own private list (common/geodata/consts.go): loopback, LAN, CGNAT and reserved ranges, local-only names.
    bool IsPrivateHost(const QString& host);

    QString getHeadersString(const QStringList& headers);

    QStringList parseHeaderPairs(const QString& rawHeader);
}
