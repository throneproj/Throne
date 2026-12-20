#pragma once
#include <QString>
#include <QStringList>

namespace Configs {
    // The resume target / remember_id when nothing is selected. Consumers test < 0.
    constexpr int NoProfileId = -1919;

    namespace DomainMatcher {
        enum DomainMatcher {
            DEFAULT,
            MPH,
        };
    }

    namespace DomainStrategy {
        inline QStringList DomainStrategy = {"", "ipv4_only", "ipv6_only", "prefer_ipv4", "prefer_ipv6"};
    }

    namespace SingboxOptions {
        inline QStringList SniffProtocols = {"http", "tls", "quic", "stun", "wireguard", "tailscale-disco", "dns", "bittorrent", "dtls", "ssh", "rdp", "ntp"};
        inline QStringList ActionTypes = {"route", "reject", "hijack-dns", "route-options", "sniff", "resolve"};
        inline QStringList rejectMethods = {"default", "drop", "reply"};
    }

    namespace CoreType {
        enum CoreType {
            SING_BOX,
        };
    }

    namespace Information {
        inline QString SimpleRuleInfo = "You can add rules with the following format:\ndomain:<your-domain>\nsuffix:<your-domain-suffix>\nkeyword:<your-domain-keyword>\nregex:<your-domain-keyword>\nruleset:<ruleset-name> or ruleset:<remote-ruleset-URL>\nip:<ip-cidr>\nprocessName:<process name>\nprocessPath:<process path>\nRules are validated on tab change or when pressing trying to save and exit.";
        inline QString CustomIconManual = "To choose custom icons, you need to choose png images with an equal width and height (eg 512*512). Their names should be of \n(Off.png, Proxy.png, Throne.png, Tun.png) So that each will be used in the appropriate state of the app. \nYou can provide a subset of the said images and only the corresponding states will be using them.\nIt is suggested that each image's size be less than 100KB.";
        inline QStringList iconNames = {"Off.png", "Proxy.png", "Throne.png", "Tun.png"};
    }

    namespace TestConfig
    {
        enum SpeedTestMode
        {
            FULL,
            DL,
            UL,
            SIMPLEDL,
        };
    }

    namespace Mirrors
    {
        enum Mirrors
        {
            GITHUB,
            CLOUDFLARE,
            GCORE,
            QUANTIL,
            FASTLY,
            CDN,
        };
    }

    namespace Xray {
        inline QStringList XrayLogLevels = {"debug", "info", "warning", "error", "none"};
        inline QStringList XrayVlessPreferenceString = {"XHTTP Only", "XHTTP And Reality", "All VLESS"};
        enum XrayVlessPreference {
            XhttpOnly,
            XhttpAndReality,
            AllVLESS,
        };

        struct GeoAssetProvider {
            QString name;
            QString geoip;
            QString geosite;
        };

        // Both files must come from one provider; v2fly publishes its geosite as dlc.dat.
        inline QList<GeoAssetProvider> XrayGeoAssetProviders = {
            {"Loyalsoldier (global / China)",
             "https://github.com/Loyalsoldier/v2ray-rules-dat/raw/release/geoip.dat",
             "https://github.com/Loyalsoldier/v2ray-rules-dat/raw/release/geosite.dat"},
            {"Chocolate4U (Iran)",
             "https://github.com/Chocolate4U/Iran-v2ray-rules/raw/release/geoip.dat",
             "https://github.com/Chocolate4U/Iran-v2ray-rules/raw/release/geosite.dat"},
            {"runetfreedom (Russia)",
             "https://github.com/runetfreedom/russia-v2ray-rules-dat/raw/release/geoip.dat",
             "https://github.com/runetfreedom/russia-v2ray-rules-dat/raw/release/geosite.dat"},
            {"v2fly (upstream)",
             "https://github.com/v2fly/geoip/releases/latest/download/geoip.dat",
             "https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat"},
        };
    }
} // namespace Configs
