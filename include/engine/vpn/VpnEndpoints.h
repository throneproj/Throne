#pragma once

#include <memory>

#include <QMap>
#include <QString>
#include <QStringList>

namespace libcore {
    struct VPNEndpointStatus;
}

namespace Configs {
    class Profile;
}

namespace Stats {
    // Qt-side copy of libcore::VPNEndpointStatus, built off the UI thread.
    struct VpnEndpointView {
        QString tag;
        QString displayName;
        QString state;
        QString error;
        QString server;
        QString network;
        QString cipher;
        QStringList ipv4;
        QStringList ipv6;
        QStringList dns;
        QStringList routes;
        QStringList excludedRoutes;
        QStringList domains;
        int mtu = 0;
        qint64 connectedSince = 0;
        bool connected = false;
    };

    VpnEndpointView MakeVpnEndpointView(const libcore::VPNEndpointStatus &status);

    QString VpnStateText(const QString &state);

    QString HumanizeDuration(qint64 seconds);

    // Tag -> profile id from the last build; a live status only carries its config tag.
    void SetVpnEndpointProfiles(const QMap<QString, int> &tagToProfileID, const QString &exitTag = QStringLiteral("proxy"));

    QString VpnEndpointDisplayName(const QString &tag);

    int VpnEndpointProfileID(const QString &tag);

    // The tag of the VPN the running path ends in, when it ends in one.
    QString VpnExitTag();

    // The VPN endpoint a profile exits through, itself or the last hop of its chain; null when none.
    std::shared_ptr<Configs::Profile> VpnExitEndpoint(const std::shared_ptr<Configs::Profile> &ent);

    // Whether a connected VPN on this tag shows its state where other profiles show their exit country. A Tailscale exit
    // node leads to the internet like any proxy, so its country is looked up instead.
    bool VpnStateHidesCountry(const QString &tag);

    QString VpnExitStateText(const QString &state, const QString &error);

    // The running profile's VPN exit state; blocks on an RPC, so never call it from the UI thread. Empty without one.
    QString LiveVpnStateText(bool *connected = nullptr);

    // LiveVpnStateText, but only once connected.
    QString LiveVpnConnectOkText();
} // namespace Stats
