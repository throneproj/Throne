#pragma once

#include <QJsonObject>
#include <QStringList>

namespace libcore {
    struct TestReq;
    struct SpeedTestRequest;
}

namespace Configs {
    // Snapshot only the network information of an authorized endpoint. Session keys stay in the core.
    class DefguardProbe {
    public:
        DefguardProbe() = default;
        DefguardProbe(const QJsonObject &endpoint, const QStringList &dnsServers);

        void configureLatency(libcore::TestReq &request) const;
        QString configureSpeed(libcore::SpeedTestRequest &request) const;

    private:
        bool allows(const QString &address) const;
        QStringList networks;
        QStringList servers;
        bool split = true;
    };
}
