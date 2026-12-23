#pragma once
#include <QJsonObject>
#include <QJsonValue>
#include <QUrlQuery>

#include <climits>

namespace Configs
{
    // Import gate for an optional value: a non-empty rule message is reported as ignored and the value is not kept.
    bool AcceptOptional(const QString& field, const QString& message, const QString& value = {});

    // A whole number in [min, max]; anything else leaves target unchanged and is reported.
    void ReadQueryInt(const QUrlQuery& query, const QString& key, int& target, int min = 0, int max = INT_MAX);

    // sing-box Listable values: one string or an array of strings; other JSON types are reported and skipped.
    QStringList JsonStringList(const QJsonValue& value, const QString& field);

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

    QString toAceHost(const QString& host);

    // Xray's own private list (common/geodata/consts.go): loopback, LAN, CGNAT and reserved ranges, local-only names.
    bool IsPrivateHost(const QString& host);

    QString getHeadersString(const QStringList& headers);

    QStringList parseHeaderPairs(const QString& rawHeader);
}
