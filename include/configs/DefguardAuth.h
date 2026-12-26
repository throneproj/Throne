#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>

class QObject;

namespace Configs {
    class defguard;
}

namespace DefguardAuth {
    struct Reply {
        QJsonObject body;
        QString cookie;
        QString error;
        int status = 0;
        QString reason;
    };

    struct CallUi {
        // Optional Qt object whose canceled() signal interrupts the wait (a QProgressDialog).
        QObject *cancelSource = nullptr;
        std::function<bool()> wasCanceled;
        std::function<bool()> cancelled;
        std::function<void()> show;
        std::function<void()> hide;
    };

    // Runs the unprivileged ThroneDefguard helper. Non-UI: without callbacks it waits
    // without showing anything. The process is killed on cancellation or timeout.
    Reply call(const QString &operation, const QString &proxy = {}, const QJsonObject &body = {},
               const QString &cookie = {}, const CallUi &ui = {});

    struct Options {
        // false: unattended/API/headless path. Only OTP Manager TOTP is accepted; prompts,
        // Email and OIDC fail closed with an explicit error.
        bool interactive = false;
        std::function<Reply(const QString &operation, const QString &proxy, const QJsonObject &body, const QString &cookie)> transport;
        std::function<QString(const QStringList &options)> chooseMethod;
        std::function<QString(const QString &method, const QString &location, const QString &proxy)> promptCode;
        std::function<bool(const QUrl &url)> openUrl;
        std::function<void(int milliseconds)> wait;
        std::function<bool()> cancelled;
    };

    struct Result {
        QJsonObject endpoint;
        QString error;
    };

    Options nonInteractiveOptions();

    // Display only. Protocol choices and callbacks use the original method IDs.
    QString methodLabel(const QString &method);

    // Exactly one valid TOTP entry in OTP Manager, or an explicit error.
    QString totpCode(QString *error);

    // Resolves the local credential into a WireGuard endpoint for this start only.
    // Session PSKs stay in the returned object and are never persisted.
    Result authorize(const Configs::defguard &profile, const Options &options);
    Result authorizeProfile(int profileId, const Options &options);
} // namespace DefguardAuth
