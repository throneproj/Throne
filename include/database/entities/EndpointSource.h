#pragma once

#include <QJsonObject>
#include <QString>

namespace Configs {
    // Where a profile's server address comes from when its config is built.
    struct EndpointSource {
        // Inherit and Own both dial the profile's own address; Own is what escapes an IP list.
        enum class Mode { Inherit, Own, IpList };

        Mode mode = Mode::Inherit;
        // Mode::IpList only.
        int ipListId = -1;

        [[nodiscard]] QJsonObject ToJson() const;

        static EndpointSource FromJson(const QJsonObject &json);

        bool operator==(const EndpointSource &other) const = default;
    };
} // namespace Configs
