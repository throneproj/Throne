#include <include/database/entities/Profile.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include "include/global/Configs.hpp"

namespace Configs
{
    Profile::Profile(Configs::outbound *outbound, const QString &type_)
    {
        if (!type_.isEmpty()) this->type = type_;


        if (outbound != nullptr) {
            this->outbound = std::shared_ptr<Configs::outbound>(outbound);
        }
    }

    void Profile::ClearTestResults() {
        test_country.clear();
        ip_out.clear();
        service_checks.clear();
        latency = 0;
        latency_at = 0;
        dl_speed.clear();
        ul_speed.clear();
    }

    void Profile::SetLatency(int ms) {
        latency = ms;
        // 0 means "never measured", so a reset must clear the stamp rather than record now.
        latency_at = ms == 0 ? 0 : QDateTime::currentSecsSinceEpoch();
    }

    QString Profile::DisplayLatency() const {
        if (latency == kLatencyConnectOnly) return QObject::tr("Connect OK");
        if (latency == kLatencyInconclusive) return QObject::tr("Unknown");
        if (latency == kLatencyStalled) return QObject::tr("Stalls");
        if (latency < 0) return QObject::tr("Unavailable");
        return latency > 0 ? QStringLiteral("%1 ms").arg(latency) : QString();
    }

    QString Profile::DisplayExitIP() const {
        QString result;
        if (!test_country.isEmpty()) result = CountryCodeToFlag(test_country);
        if (!ip_out.isEmpty()) {
            if (!result.isEmpty()) result += ' ';
            result += ip_out;
        }
        return result.isEmpty() ? result : UNICODE_LRO + result;
    }

    QString Profile::DisplaySpeed() const {
        QString result;
        if (!dl_speed.isEmpty()) result = QStringLiteral("↓") + dl_speed;
        if (!ul_speed.isEmpty()) {
            if (!result.isEmpty()) result += ' ';
            result += QStringLiteral("↑") + ul_speed;
        }
        return result;
    }

    QString Profile::DisplayTestResult() const {
        QString result = DisplayLatency();
        const auto append = [&result](const QString &value) {
            if (value.isEmpty()) return;
            if (!result.isEmpty()) result += ' ';
            result += value;
        };
        append(DisplayExitIP());
        append(DisplaySpeed());
        return result;
    }

    qint64 Profile::ServiceCheckedAt() const {
        if (service_checks.isEmpty()) return 0;
        return QJsonDocument::fromJson(service_checks.toUtf8()).object()["at"].toInteger();
    }

    ServiceReach Profile::ReachOf(const QStringList &serviceIds) const {
        const auto result = QJsonDocument::fromJson(service_checks.toUtf8()).object();
        if (!result["error"].toString().isEmpty()) return ServiceReach::Unchecked;
        QHash<QString, bool> reached;
        for (const auto &value : result["checks"].toArray()) {
            const auto check = value.toObject();
            const auto status = check["status"].toString();
            reached.insert(check["id"].toString(), status == QLatin1String("available") || status == QLatin1String("partial"));
        }
        auto reach = ServiceReach::Reached;
        for (const auto &id : serviceIds) {
            const auto it = reached.constFind(id);
            if (it == reached.cend()) reach = ServiceReach::Unchecked;
            else if (!*it) return ServiceReach::Missed;
        }
        return reach;
    }

    QString Profile::DisplayTraffic() const {
        if (traffic_downlink + traffic_uplink == 0) return "";
        return UNICODE_LRO + QString("%1↑ %2↓").arg(ReadableSize(traffic_uplink), ReadableSize(traffic_downlink));
    }

    void Profile::ResetTraffic() {
        traffic_downlink = 0;
        traffic_uplink = 0;
    }

        QString ProfileFilter_ent_key(const std::shared_ptr<Configs::Profile> &ent, bool ignoreMetadata) {
        auto key = ent->outbound->ExportJsonLink(ignoreMetadata);
        return key;
    }

    QString ProfileFilter_ent_identity_key(const std::shared_ptr<Configs::Profile> &ent) {
        auto obj = ent->outbound->ExportIdentity();
        return ent->type + "|" + QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }

    void ProfileFilter::Uniq(const QList<std::shared_ptr<Profile>> &in,
                             QList<std::shared_ptr<Profile>> &out,
                             bool keep_last, bool ignoreMetadata) {
        QMap<QString, std::shared_ptr<Profile>> hashMap;

        for (const auto &ent: in) {
            QString key = ProfileFilter_ent_key(ent, ignoreMetadata);
            if (hashMap.contains(key)) {
                if (keep_last) {
                    out.removeAll(hashMap[key]);
                    hashMap[key] = ent;
                    out += ent;
                }
            } else {
                hashMap[key] = ent;
                out += ent;
            }
        }
    }

    void ProfileFilter::Common(const QList<std::shared_ptr<Profile>> &src,
                               const QList<std::shared_ptr<Profile>> &dst,
                               QList<std::shared_ptr<Profile>> &outSrc,
                               QList<std::shared_ptr<Profile>> &outDst,
                               bool ignoreMetadata) {
        QMap<QString, QList<std::shared_ptr<Profile>>> srcByKey;

        for (const auto &ent: src) {
            srcByKey[ProfileFilter_ent_key(ent, ignoreMetadata)].append(ent);
        }
        // A src entry can be claimed once: handing the same one to every dst duplicate collapses N identical servers into one profile (#1775).
        for (const auto &ent: dst) {
            auto it = srcByKey.find(ProfileFilter_ent_key(ent, ignoreMetadata));
            if (it == srcByKey.end() || it->isEmpty()) continue;
            outDst += ent;
            outSrc += it->takeFirst();
        }
    }

    void ProfileFilter::OnlyInSrc(const QList<std::shared_ptr<Profile>> &src,
                                  const QList<std::shared_ptr<Profile>> &dst,
                                  QList<std::shared_ptr<Profile>> &out,
                                  bool ignoreMetadata) {
        QMap<QString, bool> hashMap;

        for (const auto &ent: dst) {
            QString key = ProfileFilter_ent_key(ent, ignoreMetadata);
            hashMap[key] = true;
        }
        for (const auto &ent: src) {
            QString key = ProfileFilter_ent_key(ent, ignoreMetadata);
            if (!hashMap.contains(key)) out += ent;
        }
    }

    void ProfileFilter::OnlyInSrc_ByPointer(const QList<std::shared_ptr<Profile>> &src,
                                            const QList<std::shared_ptr<Profile>> &dst,
                                            QList<std::shared_ptr<Profile>> &out) {
        for (const auto &ent: src) {
            if (!dst.contains(ent)) out += ent;
        }
    }

    void ProfileFilter::ChangedByIdentity(QList<std::shared_ptr<Profile>> &src,
                                          QList<std::shared_ptr<Profile>> &dst,
                                          QList<std::shared_ptr<Profile>> &changedSrc,
                                          QList<std::shared_ptr<Profile>> &changedDst) {
        QMap<QString, QList<std::shared_ptr<Profile>>> srcByKey;
        for (const auto &ent: src) {
            srcByKey[ProfileFilter_ent_identity_key(ent)].append(ent);
        }

        QSet<Profile *> matchedSrc;
        QList<std::shared_ptr<Profile>> remainingDst;
        for (const auto &ent: dst) {
            auto &bucket = srcByKey[ProfileFilter_ent_identity_key(ent)];
            if (bucket.isEmpty()) {
                remainingDst += ent;
                continue;
            }
            auto srcEnt = bucket.takeFirst();
            changedSrc += srcEnt;
            changedDst += ent;
            matchedSrc.insert(srcEnt.get());
        }

        QList<std::shared_ptr<Profile>> remainingSrc;
        for (const auto &ent: src) {
            if (!matchedSrc.contains(ent.get())) remainingSrc += ent;
        }
        src = remainingSrc;
        dst = remainingDst;
    }
}
