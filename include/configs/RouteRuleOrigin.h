#pragma once

#include <QList>
#include <QString>

namespace Configs
{
    enum class RouteRuleOriginKind {
        ProfileRule,
        RawRule,
        XrayBridge,
        ExtraCore,
        SystemDns,
        Sniff,
        Resolve,
        DnsHijack,
        DnsInboundReject,
        AdBlock,
        EndpointGate,
        L3Bridge,
        TunnelGate,
        BlockFinal,
        DefguardAllowedIPs,
    };

    // profileRule indexes the stored rules. EndpointGate and DefguardAllowedIPs use name for the outbound tag.
    struct RouteRuleOrigin {
        RouteRuleOriginKind kind = RouteRuleOriginKind::ProfileRule;
        int profileRule = -1;
        QString name;
    };
}
