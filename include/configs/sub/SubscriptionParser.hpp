#pragma once

#include "include/database/entities/Profile.h"
#include "include/global/Validation.hpp"

#include <QByteArray>
#include <QString>

#include <functional>
#include <memory>

namespace Subscription {
    // A subscription a document points to without carrying its profiles (a Clash proxy-provider, another app's subscription link).
    struct LinkedSubscription {
        QString name;
        QString url;
    };

    // One per parsed item that was refused or carries issues. `source` must never be the raw link (it holds secrets).
    struct ParseReport {
        QString source;
        bool imported = false;
        Validation::Issues issues;
        // About the whole document (no proxies list, broken JSON), not one profile: counted neither as failed nor as warned.
        bool document = false;
        QList<LinkedSubscription> subscriptions;
    };

    struct ParseSink {
        std::function<void(std::shared_ptr<Configs::Profile>)> profile;
        std::function<void(const ParseReport &)> report;
        // For text the user pasted or opened: a web address among its lines is reported as a subscription, not read as an HTTP proxy,
        // and the full file paths of a VPN config are looked up.
        bool offerAddresses = false;
    };

    // Profiles are handed to the sink in document order; the body is consumed in place.
    // fileName names the profile of a file that holds just one and gives it no name of its own.
    void ParseDocument(QByteArray body, const ParseSink &sink, const QString &fileName = {});

    // The first "<scheme>://routing/..." line of a subscription body (base64 or plain), or empty.
    QString ShippedRoutingLink(QByteArray body);

    // What another app's import link (happ://add/..., *://install-config?url=..., sing-box://import-remote-profile?url=...)
    // or a throne://addsub link carries.
    struct WrappedSubscription {
        // The http(s) subscription URL; empty when there is none.
        QString url;
        QString name;
        // Why a wrapper was refused: encrypted, or no http(s) URL inside.
        QString refusal;
        // The link is no subscription wrapper at all.
        [[nodiscard]] bool none() const { return url.isEmpty() && refusal.isEmpty(); }
    };

    WrappedSubscription UnwrapSubscriptionLink(const QString &link);
}
