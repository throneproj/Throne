#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>

#include <functional>
#include <memory>

namespace Configs
{
    class Group;
    class Profile;
    enum class HopRole;

    enum class HopKind { Missing, SingBox, Direct, Xray, ExtraCore, SingBoxFullConfig, XrayFullConfig, Chain, AutoSelector };

    HopKind HopKindOf(const std::shared_ptr<Profile> &profile);

    enum class HopProblem
    {
        None,
        Missing,
        Chain,
        AutoSelector,
        SingBoxFullConfig,
        TwoExtraCores,
        TwoXrayFullConfigs,
        ExtraCoreWithXrayFullConfig,
        XrayFullConfigWithXray,
        ExtraCoreNotFinal,
        XrayFullConfigNotFinal,
        TooManySwitches,
        DirectNotFinal,
    };

    struct HopScan
    {
        HopProblem problem = HopProblem::None;
        // The local bridges the path needs, also when it has a problem.
        bool singToXray = false;
        bool xrayToSing = false;
    };

    // Hops in build order, exit first. tailIntoSing: the last one dials an outbound of the sing-box core built elsewhere.
    HopScan ScanHops(const QList<HopKind> &exitFirst, bool tailIntoSing = false);

    // Empty for None.
    QString HopProblemText(HopProblem problem);

    // Whether a profile of this kind can hold that place in a group at all.
    bool CanBeGroupProxy(HopKind kind, HopRole role);

    // Every profile in the database that cannot hold that place.
    QSet<int> UnusableGroupProxies(HopRole role);

    // ent alone, or a chain's hops exit first, the reverse of how a chain stores them.
    QList<int> OwnHops(const std::shared_ptr<Profile> &ent);

    // The group's landing proxy is the exit, its front proxy the hop dialed directly.
    QList<int> WithGroupHops(QList<int> exitFirst, const std::shared_ptr<Group> &group);

    // Differs once any hop that ent runs through, those of its group included, has other settings; names do not count.
    // otherHops, for many keys in a row: keeps what a front proxy adds, so that it is not loaded again for each of them.
    QByteArray PathKey(const std::shared_ptr<Profile> &ent, QHash<int, QByteArray> *otherHops = nullptr);

    // By profile id.
    using PathKeys = QHash<int, QByteArray>;

    // A build reads profiles through its overrides, everything else from the database.
    using ProfileGetter = std::function<std::shared_ptr<Profile>(int)>;

    // Why the group's front or landing proxy stops every profile of the group; empty when it does not.
    QString GroupProxyProblem(const Group &group, const ProfileGetter &getProfile);

    // Why ent cannot run between its group's proxies; empty also when ent does not work without them either.
    QString GroupPathProblem(const std::shared_ptr<Profile> &ent, const ProfileGetter &getProfile);

    // The same for an unsaved chain or a part of one, exit first, in a group whose proxies are usable. inGroup: with those proxies.
    QString GroupHopsProblem(const QString &name, const QList<int> &own, const QList<int> &inGroup, const Group &group, const ProfileGetter &getProfile);

    // The profile that carries profile's handshakes while it is dialed directly; -1 when it sends them itself.
    int HandshakeCarrier(const Profile &profile);

    // Why the handshakes of a hop dialed directly cannot be carried; empty when they can or need not be.
    QString HandshakeProblem(const std::shared_ptr<Profile> &hop, const ProfileGetter &getProfile);

    struct RouteOutboundIssue
    {
        // Empty when a routing rule can send traffic to the profile.
        QString text;
        // The front or landing proxy of its group is in the way; without one the profile could be used.
        bool ofGroup = false;
    };

    RouteOutboundIssue RouteOutboundProblem(const std::shared_ptr<Profile> &ent, const ProfileGetter &getProfile);

    // Every profile in the database with a RouteOutboundProblem.
    QSet<int> UnroutableProfiles();

    // Resolves the directly dialed TCP server host and port for TCPing (following chains and group front proxies).
    // Returns false for UDP-only, serverless, or otherwise non-TCP profiles.
    bool ResolveTcpingEndpoint(const std::shared_ptr<Profile> &profile, QString *host, int *port);
}
