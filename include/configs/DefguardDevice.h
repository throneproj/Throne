#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace Defguard {
    enum class EnrollmentFactor { Totp, Email };
    enum class EnrollmentAction { DeviceOnly, ActivateAccount, Unknown };
    EnrollmentAction enrollmentAction(const QJsonObject &user, bool accountInvitation);
    QJsonObject enrollmentMfaRequest(EnrollmentFactor factor, const QString &code = {});
    bool validEnrollmentPassword(const QString &password);
    QString availableDeviceName(const QString &name, const QJsonArray &usedNames);
    bool matchesEnrollment(const QJsonObject &device, const QJsonObject &start, const QString &proxy, const QString &name);
    bool activationPending(const QJsonObject &device);
    bool needsEnrollmentRefresh(const QJsonObject &device);

    bool validProxy(const QString &value);
    bool validKey(const QString &value);
    QString networkID(const QJsonObject &location);
    QJsonObject selectedLocation(const QJsonObject &device, const QString &id);
    // The location's advertised DNS servers, validated and in their canonical IP form; empty when none are usable.
    QStringList locationDnsServers(const QJsonObject &device, const QString &id);
    QString policyError(const QJsonObject &device, const QJsonObject &location);
    bool requiresMfa(const QJsonObject &location);
    // An MFA location still requires a session PSK before dispatch to the core.
    QString prepareEndpoint(const QJsonObject &device, const QJsonObject &location, QJsonObject &endpoint);
    bool sameAccount(const QJsonObject &device, const QJsonObject &response);

    // Use the same validation and field selection for enrollment, refresh and legacy imports.
    QString normalizeDevice(const QJsonObject &device, const QJsonObject &response, QJsonObject &updated);
} // namespace Defguard
