#include "include/configs/outbounds/sstp.h"

#include "include/configs/common/utils.h"

namespace Configs {
    bool sstp::ParseFromJson(const QJsonObject& object)
    {
        if (object.isEmpty() || object["type"].toString() != "sstp") return false;
        outbound::ParseFromJson(object);
        if (object.contains("username")) username = object["username"].toString();
        if (object.contains("password")) password = object["password"].toString();
        if (object.contains("tls")) tls->ParseFromJson(object["tls"].toObject());
        tls->enabled = true;
        // An SSTP server never speaks REALITY.
        tls->reality->enabled = false;
        return true;
    }

    // SSTP has no share link format.
    QString sstp::ExportToLink()
    {
        return {};
    }

    QJsonObject sstp::ExportToJson()
    {
        QJsonObject object;
        object["type"] = "sstp";
        mergeJsonObjects(object, outbound::ExportToJson());
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        object["tls"] = tls->ExportToJson();
        return object;
    }

    BuildResult sstp::Build()
    {
        tls->enabled = true;
        QJsonObject object;
        object["type"] = "sstp";
        if (!name.isEmpty()) object["tag"] = name;
        const auto base = outbound::Build();
        if (!base.error.isEmpty()) return {{}, base.error};
        mergeJsonObjects(object, base.object);
        if (!username.isEmpty()) object["username"] = username;
        if (!password.isEmpty()) object["password"] = password;
        // TLS::Build fails only on REALITY, which an SSTP server never speaks.
        auto tlsObject = tls->Build().object;
        tlsObject.remove("reality");
        object["tls"] = tlsObject;
        return {object, ""};
    }

    QString sstp::DisplayType()
    {
        return "SSTP";
    }
}
