#include "include/configs/outbounds/netbird.h"

#include <QJsonArray>
#include <include/global/Utils.hpp>

#include "include/configs/common/NodeState.h"
#include "include/configs/common/utils.h"

namespace Configs {
    namespace Checks {
        QString NetBirdManagementUrl(const QString& text)
        {
            return Validation::Url(text, {"https", "http"});
        }

        QString NetBirdSetupKey(const QString& text)
        {
            return Validation::Uuid(text, Validation::Empty::Allowed);
        }

        QString NetBirdPresharedKey(const QString& text)
        {
            return Validation::Base64Key(text, 32, false, true, Validation::Empty::Allowed);
        }
    }

    bool netbird::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "netbird") return false;
        outbound::ParseFromJson(object);
        if (const auto url = object["management_url"].toString().trimmed(); !url.isEmpty()) management_url = url;
        if (object.contains("setup_key")) setup_key = object["setup_key"].toString().trimmed();
        if (object.contains("hostname")) hostname = object["hostname"].toString();
        if (object.contains("exit_node")) exit_node = object["exit_node"].toString();
        if (object.contains("pre_shared_key")) pre_shared_key = object["pre_shared_key"].toString().trimmed();
        ReadChecked(object, "post_quantum", post_quantum, Validation::Rules::OneOf(kNetBirdPostQuantum));
        if (object.contains("extra_dns_labels")) extra_dns_labels = JsonStringList(object["extra_dns_labels"], "extra_dns_labels");
        if (object.contains("tunnel_dns")) tunnel_dns = object["tunnel_dns"].toString();
        return true;
    }

    QString netbird::ExportToLink()
    {
        return {};
    }

    QJsonObject netbird::Fields() const
    {
        QJsonObject object;
        object["type"] = "netbird";
        if (!management_url.isEmpty()) object["management_url"] = management_url;
        if (!setup_key.isEmpty()) object["setup_key"] = setup_key;
        if (!hostname.isEmpty()) object["hostname"] = hostname;
        if (!exit_node.isEmpty()) object["exit_node"] = exit_node;
        if (!pre_shared_key.isEmpty()) object["pre_shared_key"] = pre_shared_key;
        if (!post_quantum.isEmpty()) object["post_quantum"] = post_quantum;
        if (!extra_dns_labels.isEmpty()) object["extra_dns_labels"] = QListStr2QJsonArray(extra_dns_labels);
        return object;
    }

    QJsonObject netbird::ExportToJson()
    {
        auto object = Fields();
        object["tag"] = name;
        object["tunnel_dns"] = tunnel_dns;
        return object;
    }

    BuildResult netbird::Build()
    {
        auto object = Fields();
        // An unsaved profile has no folder of its own and runs in the one the core falls back to.
        if (profile_id >= 0) object["state_directory"] = NodeState::Folder(NodeState::kNetBirdRoot, profile_id);
        return {object, ""};
    }

    void netbird::DetourTraffic(QJsonObject& endpoint) const
    {
        const QJsonObject dialer{{"detour", endpoint["detour"]}};
        endpoint["relay_dialer"] = dialer;
        endpoint["wireguard_dialer"] = dialer;
    }

    void netbird::SetAddress(QString newAddr)
    {
        management_url = newAddr;
    }

    QString netbird::GetAddress()
    {
        return management_url;
    }

    QString netbird::DisplayAddress()
    {
        return management_url;
    }

    QString netbird::DisplayType()
    {
        return "NetBird";
    }

    SecurityInfo netbird::GetSecurity()
    {
        return {QObject::tr("Encrypted"), "WireGuard", SecurityLevel::Secure};
    }

    bool netbird::IsEndpoint()
    {
        return true;
    }

    bool netbird::SupportsCredentialStrip() const
    {
        return true;
    }

    void netbird::StripCredentials()
    {
        setup_key.clear();
        pre_shared_key.clear();
    }

    void netbird::Validate(Validation::Issues& issues)
    {
        outbound::Validate(issues);
        const auto report = [&issues](const QString& field, const QString& message, const QString& value = {}) {
            if (!message.isEmpty()) issues << Validation::Issue{Validation::Severity::Error, field, message, value};
        };
        report("management_url", Checks::NetBirdManagementUrl(management_url), management_url);
        report("setup_key", Checks::NetBirdSetupKey(setup_key));
        report("pre_shared_key", Checks::NetBirdPresharedKey(pre_shared_key));
        report("post_quantum", Validation::OneOf(post_quantum, kNetBirdPostQuantum), post_quantum);
    }
}
