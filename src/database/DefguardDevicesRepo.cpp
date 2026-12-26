#include "include/database/DefguardDevicesRepo.h"
#include "include/configs/DefguardDevice.h"
#include "include/database/Database.h"
#include "include/global/Logger.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>

namespace Configs {
    namespace {
        constexpr int maxDeviceBytes = 4 * 1024 * 1024;

        bool validDeviceId(const QString &id) {
            const QUuid uuid(id);
            return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == id;
        }

        QJsonObject decodeDevice(const QByteArray &bytes) {
            const auto raw = QJsonDocument::fromJson(bytes).object();
            QJsonObject device;
            if (!Defguard::normalizeDevice(raw, raw, device).isEmpty()) return {};
            for (const auto *flag : {"pending_activation", "enrollment_mfa_required"}) {
                if (raw.contains(flag) && !raw.value(flag).isBool()) return {};
                if (raw.value(flag).toBool()) device[flag] = true;
            }
            return device;
        }

        constexpr auto insertDevice =
            "INSERT INTO defguard_devices (id, device_json) VALUES (?, ?) ON CONFLICT(id) DO NOTHING";
    } // namespace

    DefguardDevicesRepo::DefguardDevicesRepo(Database &database) : db(database) {
        db.execThrow(R"(
            CREATE TABLE IF NOT EXISTS defguard_devices (
                id TEXT PRIMARY KEY NOT NULL,
                device_json TEXT NOT NULL
            )
        )");
    }

    QStringList DefguardDevicesRepo::Ids() const {
        QStringList ids;
        db.read("SELECT id FROM defguard_devices ORDER BY id", [&](SQLite::Statement &row) {
            const auto id = QString::fromStdString(row.getColumn(0).getString());
            if (validDeviceId(id)) ids.append(id);
        });
        return ids;
    }

    QJsonObject DefguardDevicesRepo::Load(const QString &id) const {
        if (!validDeviceId(id)) return {};
        QJsonObject result;
        db.read("SELECT device_json FROM defguard_devices WHERE id = ?", [&](SQLite::Statement &row) {
            const auto column = row.getColumn(0);
            if (column.getBytes() <= maxDeviceBytes)
                result = decodeDevice(QByteArray(column.getText(), column.getBytes()));
        }, id.toStdString());
        return result;
    }

    bool DefguardDevicesRepo::Forget(const QString &id) {
        return validDeviceId(id) && db.execChanges("DELETE FROM defguard_devices WHERE id = ?", id.toStdString()) == 1;
    }

    QString DefguardDevicesRepo::Apply(const QString &id, QJsonObject &device, const QJsonObject &response, Update update) {
        if ((update == Update::Refresh || update == Update::RequireMfa) && Defguard::activationPending(device))
            return Defguard::policyError(device, {});
        QJsonObject updated;
        const auto error = Defguard::normalizeDevice(device, response, updated);
        if (!error.isEmpty()) return error;
        // Polling and device refresh cannot complete account enrollment.
        if (update == Update::PendingActivation) updated["pending_activation"] = true;
        if (update == Update::RequireMfa ||
            (update == Update::Refresh && device.value("enrollment_mfa_required").toBool()))
            updated["enrollment_mfa_required"] = true;
        const auto bytes = QJsonDocument(updated).toJson(QJsonDocument::Compact);
        if (!validDeviceId(id) || bytes.size() > maxDeviceBytes)
            return QObject::tr("Could not save local Defguard credentials.");

        // A dialog can process events while waiting for Edge. Check and replace in one
        // transaction so a late response cannot undo a removal or a newer token rotation.
        bool stale = false;
        const bool stored = db.transaction("DefguardDevicesRepo::Apply", [&] {
            if (!device.contains("configs"))
                return db.execThrow(insertDevice, id.toStdString(), bytes.toStdString()) == 1;
            if (Load(id) != device) {
                stale = true;
                return false;
            }
            return updated == device || db.execThrow("UPDATE defguard_devices SET device_json = ? WHERE id = ?",
                                                      bytes.toStdString(), id.toStdString()) == 1;
        });
        if (stale) return QObject::tr("The local Defguard device changed. Open the profile again.");
        if (!stored) return QObject::tr("Could not save local Defguard credentials.");
        device = updated;
        return {};
    }

    bool DefguardDevicesRepo::MigrateLegacy(const QString &directory, bool referencedOnly) {
        if (directory.isEmpty() || QFileInfo(directory).isSymLink()) return false;
        const QDir dir(directory);
        if (!dir.exists()) return true;
        if (!dir.isReadable()) return false;

        // The old directory was shared by all data directories. A custom -appdata
        // database must not collect credentials belonging to unrelated profiles.
        QSet<QString> referenced;
        if (referencedOnly) {
            db.read("SELECT outbound_json FROM profiles WHERE type = 'defguard'", [&](SQLite::Statement &row) {
                const auto profile = QJsonDocument::fromJson(row.getColumn(0).getText()).object();
                referenced.insert(profile.value("credential_id").toString());
            });
        }
        bool complete = true;
        for (const auto &info : dir.entryInfoList({"*.json"}, QDir::Files | QDir::NoSymLinks)) {
            const auto id = info.completeBaseName();
            if (!validDeviceId(id) || (referencedOnly && !referenced.contains(id))) continue;
            QFile file(info.filePath());
            if (!file.open(QIODevice::ReadOnly)) {
                complete = false;
                LOG_WARN("Could not read a legacy Defguard device file");
                continue;
            }
            const auto bytes = file.read(maxDeviceBytes + 1);
            if (file.error() != QFileDevice::NoError) {
                complete = false;
                LOG_WARN("Could not read a legacy Defguard device file");
                continue;
            }
            file.close();
            if (bytes.size() > maxDeviceBytes) {
                LOG_WARN("Skipped an oversized legacy Defguard device file");
                continue;
            }
            const auto device = decodeDevice(bytes);
            const auto clean = QJsonDocument(device).toJson(QJsonDocument::Compact);
            if (device.isEmpty() || clean.size() > maxDeviceBytes) {
                LOG_WARN("Skipped an invalid legacy Defguard device file");
                continue;
            }
            // Retry safely after an interrupted migration. Never replace a newer row,
            // and keep the file if the commit or the read-back fails.
            if (!db.write("DefguardDevicesRepo::MigrateLegacy", [&] {
                    db.execThrow(insertDevice, id.toStdString(), clean.toStdString());
                })) {
                complete = false;
                continue;
            }
            if (Load(id) != device) {
                LOG_WARN("Kept a conflicting legacy Defguard device file");
                continue;
            }
            if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) ||
                file.read(maxDeviceBytes + 1) != bytes || !file.remove())
                LOG_WARN("Could not remove a migrated Defguard device file");
        }
        return complete;
    }
} // namespace Configs
