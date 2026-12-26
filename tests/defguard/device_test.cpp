#include "include/configs/DefguardDevice.h"
#include "include/configs/DnsAddress.h"
#include "include/database/Database.h"
#include "include/database/DefguardDevicesRepo.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

namespace {
    QString key(char c) { return QString::fromLatin1(QByteArray(32, c).toBase64()); }

    const QJsonObject instance{{"id", "example"}, {"username", "alice"}, {"enterprise_enabled", true}};
    const QJsonObject deviceInfo{{"id", 7}, {"name", "Laptop"}, {"pubkey", key('a')}};
    const QJsonObject location{{"network_id", 2}, {"network_name", "Office"}, {"pubkey", key('b')},
                               {"assigned_ip", "10.1.2.3, fd00::2"}, {"allowed_ips", "10.0.0.0/8, fd00::/64"},
                               {"endpoint", "[2001:db8::1]:51820"}, {"mfa_enabled", true}};
    const QJsonObject identity{{"proxy_url", "https://edge.example.org"}, {"private_key", key('c')},
                               {"instance", instance}, {"device", deviceInfo}};
    const QJsonObject response{{"device", deviceInfo}, {"instance", instance}, {"token", "poll-1"},
                               {"configs", QJsonArray{location}}};
}

class DeviceTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    Configs::Database db{dir.filePath("throne.db").toStdString()};
    Configs::DefguardDevicesRepo store{db};
    QString id;
    QJsonObject device;

    // The production selective restore also advances these three ID counters.
    static void createProfileTables(Configs::Database &target) {
        target.execThrow("CREATE TABLE profiles (id INTEGER PRIMARY KEY, type TEXT, outbound_json TEXT)");
        target.execThrow("CREATE TABLE groups (id INTEGER PRIMARY KEY)");
        target.execThrow("CREATE TABLE route_profiles (id INTEGER PRIMARY KEY)");
        target.execThrow("CREATE TABLE entity_ids (profile_last_id INTEGER, group_last_id INTEGER, route_profile_last_id INTEGER)");
        target.execThrow("INSERT INTO entity_ids VALUES (0,0,0)");
    }

    static bool putFile(const QString &path, const QByteArray &data) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.flush();
    }

private slots:
    void initTestCase() {
        QVERIFY(dir.isValid());
        createProfileTables(db);
    }

    void init() {
        db.execThrow("DELETE FROM profiles");
        db.execThrow("DELETE FROM defguard_devices");
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        device = identity;
        QCOMPARE(store.Apply(id, device, response), QString());
        QCOMPARE(store.Load(id), device);
    }

    void enrollmentIntent() {
        using Defguard::EnrollmentAction;
        using Defguard::enrollmentAction;
        QJsonObject user{{"is_active", true}, {"device_names", QJsonArray{"Laptop"}}};
        for (bool invitation : {false, true}) {
            user.remove("enrolled");
            QCOMPARE(enrollmentAction(user, invitation), EnrollmentAction::Unknown);
            for (const auto &bad : QJsonArray{QJsonValue::Null, 0, "false", "true"}) {
                user["enrolled"] = bad;
                QCOMPARE(enrollmentAction(user, invitation), EnrollmentAction::Unknown);
            }
            user["enrolled"] = true;
            QCOMPARE(enrollmentAction(user, invitation), EnrollmentAction::DeviceOnly);
        }
        user["enrolled"] = false;
        QCOMPARE(enrollmentAction(user, false), EnrollmentAction::DeviceOnly);
        QCOMPARE(enrollmentAction(user, true), EnrollmentAction::ActivateAccount);
        user.remove("is_active");
        QCOMPARE(enrollmentAction(user, false), EnrollmentAction::Unknown);
        user["is_active"] = "true";
        QCOMPARE(enrollmentAction(user, false), EnrollmentAction::Unknown);
        user["is_active"] = true;
        user["password_management_disabled"] = "unknown";
        QCOMPARE(enrollmentAction(user, true), EnrollmentAction::Unknown);
        user["is_active"] = false;
        user["enrolled"] = true;
        QCOMPARE(enrollmentAction(user, false), EnrollmentAction::Unknown);
    }

    void enrollmentMfaRequests() {
        using Defguard::EnrollmentFactor;
        for (const auto factor : {EnrollmentFactor::Totp, EnrollmentFactor::Email}) {
            const QString method = factor == EnrollmentFactor::Totp ? "Totp" : "Email";
            QCOMPARE(Defguard::enrollmentMfaRequest(factor), (QJsonObject{{"method", method}}));
            QCOMPARE(Defguard::enrollmentMfaRequest(factor, "003421"),
                     (QJsonObject{{"method", method}, {"code", "003421"}}));
        }
    }

    void enrollmentPassword() {
        using Defguard::validEnrollmentPassword;
        QVERIFY(!validEnrollmentPassword("Aa1!xyz"));
        QVERIFY(validEnrollmentPassword("Aa1!xyzw"));
        QVERIFY(validEnrollmentPassword(QString::fromUtf8("Aa1!яя"))); // eight UTF-8 bytes
        QVERIFY(validEnrollmentPassword("Aa1!" + QString(124, 'z')));
        QVERIFY(!validEnrollmentPassword("Aa1!" + QString(125, 'z')));
        for (const auto *value : {"lowercase1!", "UPPERCASE1!", "NoDigits!", "NoSpecial1", "Пароль12!"})
            QVERIFY(!validEnrollmentPassword(QString::fromUtf8(value)));
    }

    void enrollmentDeviceMatch() {
        const QJsonArray taken{" Throne ", "Throne-2", "THRONE-3", "Laptop"};
        QCOMPARE(Defguard::availableDeviceName("throne", taken), "throne-4");
        QCOMPARE(Defguard::availableDeviceName(" Home  ", taken), "Home");
        const auto proxy = identity.value("proxy_url").toString();
        QVERIFY(Defguard::matchesEnrollment(device, response, proxy + "/", " LAPTOP "));
        QVERIFY(!Defguard::matchesEnrollment(device, response, proxy + "/other", "Laptop"));
        QVERIFY(!Defguard::matchesEnrollment(device, response, "https://other.example.org", "Laptop"));
        QVERIFY(!Defguard::matchesEnrollment(device, response, proxy, "desktop"));
        for (const auto &field : {"username", "id"}) {
            auto other = instance;
            other[field] = "other";
            QVERIFY(!Defguard::matchesEnrollment(device, {{"instance", other}}, proxy, "Laptop"));
        }
    }

    void pendingActivation() {
        using Update = Configs::DefguardDevicesRepo::Update;
        const auto pendingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto pending = identity;
        auto reply = response;
        reply["pending_activation"] = false;
        reply["password"] = "sensitive";
        reply["totp_secret"] = "sensitive";
        QCOMPARE(store.Apply(pendingId, pending, reply, Update::PendingActivation), QString());
        Configs::DefguardDevicesRepo reopened(db);
        QCOMPARE(reopened.Load(pendingId), pending);
        QVERIFY(Defguard::activationPending(pending));
        QVERIFY(!QJsonDocument(pending).toJson().contains("sensitive"));
        QJsonObject endpoint;
        QVERIFY(!Defguard::prepareEndpoint(pending, location, endpoint).isEmpty());
        QVERIFY(endpoint.isEmpty());
        QVERIFY(!store.Apply(pendingId, pending, response).isEmpty());
        QVERIFY(!store.Apply(pendingId, pending, response, Update::RequireMfa).isEmpty());

        auto stale = pending;
        reply["token"] = "rotated";
        QCOMPARE(store.Apply(pendingId, pending, reply, Update::PendingActivation), QString());
        QVERIFY(!store.Apply(pendingId, stale, stale, Update::Activated).isEmpty());
        QCOMPARE(store.Load(pendingId), pending);
        QCOMPARE(store.Apply(pendingId, pending, pending, Update::Activated), QString());
        QVERIFY(!Defguard::activationPending(store.Load(pendingId)));
        QCOMPARE(pending.value("private_key"), identity.value("private_key"));
        QCOMPARE(pending.value("token").toString(), "rotated");
        QCOMPARE(Defguard::prepareEndpoint(pending, location, endpoint), QString());
        reply["pending_activation"] = true;
        QCOMPARE(store.Apply(pendingId, pending, reply), QString());
        QVERIFY(!Defguard::activationPending(store.Load(pendingId)));
    }

    void clientActivationWithRequiredMfa() {
        using Update = Configs::DefguardDevicesRepo::Update;
        auto plain = location;
        plain["network_id"] = 3;
        plain["mfa_enabled"] = false;
        auto reply = response;
        reply["configs"] = QJsonArray{location, plain};
        const auto newId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto local = identity;
        QCOMPARE(store.Apply(newId, local, reply, Update::RequireMfa), QString());
        QVERIFY(!Defguard::activationPending(local));
        QVERIFY(Defguard::policyError(local, location).isEmpty());
        QVERIFY(Defguard::requiresMfa(location));
        QVERIFY(!Defguard::policyError(local, plain).isEmpty());

        // A poll can rotate the token and change locations but cannot
        // declare a previously incomplete account enrollment successful.
        reply["enrollment_mfa_required"] = false;
        reply["token"] = "poll-2";
        QCOMPARE(store.Apply(newId, local, reply), QString());
        QCOMPARE(store.Load(newId), local);
        QJsonObject endpoint;
        QVERIFY(!Defguard::prepareEndpoint(store.Load(newId), plain, endpoint).isEmpty());
        QVERIFY(endpoint.isEmpty());
        QCOMPARE(store.Apply(newId, local, reply, Update::Activated), QString());
        QCOMPARE(Defguard::prepareEndpoint(store.Load(newId), plain, endpoint), QString());
    }

    void enrollmentRefresh() {
        auto info = instance;
        info["mfa_user_state"] = QJsonObject{};
        auto loc = location;
        for (int type : {0, 1, 2}) {
            for (bool configured : {true, false}) {
                const QJsonObject method{{"method", type}, {"configured", configured}};
                loc["steps"] = QJsonArray{QJsonObject{{"methods", QJsonArray{method}}}};
                device["configs"] = QJsonArray{loc};
                for (bool enterprise : {true, false}) {
                    info["enterprise_enabled"] = enterprise;
                    device["instance"] = info;
                    QCOMPARE(Defguard::needsEnrollmentRefresh(device), !enterprise && !configured && type < 2);
                }
            }
        }
    }

    void proxyUrl() {
        QVERIFY(Defguard::validProxy("https://edge.example.org:8443/vpn"));
        for (const auto *url : {"", "http://localhost", "https://", "https://name@edge.example.org",
                                "https://edge.example.org?token=test", "https://edge.example.org/#fragment"})
            QVERIFY2(!Defguard::validProxy(url), url);
    }

    void refresh() {
        auto refresh = response;
        auto updated = location;
        updated["network_name"] = "New office";
        updated["config"] = "raw secret";
        updated["preshared_key"] = key('s');
        refresh["configs"] = QJsonArray{updated};
        refresh["proxy_url"] = "https://different.example.org";
        refresh["private_key"] = key('d');
        refresh["token"] = "poll-2";
        refresh["recovery_codes"] = "secret";
        QCOMPARE(store.Apply(id, device, refresh), QString());
        const auto saved = store.Load(id);
        QCOMPARE(saved, device);
        QCOMPARE(saved.value("token").toString(), "poll-2");
        QCOMPARE(saved.value("private_key"), identity.value("private_key"));
        QCOMPARE(saved.value("proxy_url"), identity.value("proxy_url"));
        QCOMPARE(Defguard::selectedLocation(saved, "2").value("network_name").toString(), "New office");
        const auto bytes = QJsonDocument(saved).toJson();
        QVERIFY(!bytes.contains("secret") && !bytes.contains(key('s').toLatin1()));
        refresh.remove("token");
        refresh["configs"] = QJsonArray{};
        QCOMPARE(store.Apply(id, device, refresh), QString());
        QVERIFY(Defguard::selectedLocation(store.Load(id), "2").isEmpty());
        QCOMPARE(store.Load(id).value("token").toString(), "poll-2");
    }

    void locationDnsServers() {
        auto withDns = device;
        auto loc = location;
        loc["dns"] = " 10.77.66.240, 192.168.19.240,10.77.66.240, fd00::1; not-an-ip, fe80::1%eth0";
        withDns["configs"] = QJsonArray{loc};
        QCOMPARE(Defguard::locationDnsServers(withDns, "2"),
                 (QStringList{"10.77.66.240", "192.168.19.240", "fd00::1"}));
        loc["dns"] = 42;
        withDns["configs"] = QJsonArray{loc};
        QVERIFY(Defguard::locationDnsServers(withDns, "2").isEmpty());
        QVERIFY(Defguard::locationDnsServers(device, "2").isEmpty());
        QVERIFY(Defguard::locationDnsServers(withDns, "99").isEmpty());
    }

    void publicDnsUpgrade() {
        using Configs::PublicDnsDoH;
        QVERIFY(!PublicDnsDoH("10.77.66.240"));
        QVERIFY(!PublicDnsDoH("192.168.19.240"));
        QVERIFY(!PublicDnsDoH("8.8.8.8:53"));
        const auto google = PublicDnsDoH("8.8.8.8");
        QVERIFY(google && *google == "https://8.8.8.8/dns-query");
        const auto cloudflare = PublicDnsDoH("1.1.1.1");
        QVERIFY(cloudflare && *cloudflare == "https://1.1.1.1/dns-query");
    }

    void invalidRefreshIsAtomic() {
        const auto before = device;
        for (const auto &field : {"id", "username", "enterprise_enabled", "disable_tunnels"}) {
            auto other = instance;
            other[field] = "different";
            auto reply = response;
            reply["instance"] = other;
            QVERIFY(!store.Apply(id, device, reply).isEmpty());
        }
        for (const auto &field : {"id", "pubkey"}) {
            auto other = deviceInfo;
            other[field] = key('z');
            auto reply = response;
            reply["device"] = other;
            QVERIFY(!store.Apply(id, device, reply).isEmpty());
        }
        for (const auto &field : {"network_id", "mfa_enabled", "allowed_ips", "pubkey", "endpoint", "steps",
                                  "mtu", "keepalive_interval"}) {
            auto broken = location;
            broken[field] = "invalid";
            auto reply = response;
            reply["configs"] = QJsonArray{broken};
            QVERIFY2(!store.Apply(id, device, reply).isEmpty(), field);
        }
        auto reply = response;
        reply["configs"] = QJsonArray{location, location};
        QVERIFY(!store.Apply(id, device, reply).isEmpty());
        reply.remove("configs");
        QVERIFY(!store.Apply(id, device, reply).isEmpty());
        QCOMPARE(device, before);
        QCOMPARE(store.Load(id), before);
    }

    void multiStepRefresh() {
        auto info = instance;
        info["mfa_user_state"] = QJsonObject{{"token", "secret"}};
        const QJsonObject method{{"method", 0}, {"configured", true}, {"token", "secret"}};
        const QJsonObject step{{"methods", QJsonArray{method}}, {"challenge", "secret"}};
        auto loc = location;
        loc["steps"] = QJsonArray{step};
        loc["preshared_key"] = key('s');
        auto reply = response;
        reply["instance"] = info;
        reply["configs"] = QJsonArray{loc};
        QCOMPARE(store.Apply(id, device, reply), QString());
        const auto saved = store.Load(id);
        const auto bytes = QJsonDocument(saved).toJson();
        QVERIFY(!bytes.contains("secret") && !bytes.contains(key('s').toLatin1()));
        const auto savedLoc = Defguard::selectedLocation(saved, "2");
        QVERIFY(Defguard::requiresMfa(savedLoc));
        QVERIFY(Defguard::policyError(saved, savedLoc).isEmpty());
        loc["steps"] = QJsonArray{QJsonObject{{"methods", QJsonArray{QJsonObject{{"method", 0}}}}}};
        reply["configs"] = QJsonArray{loc};
        QVERIFY(!store.Apply(id, device, reply).isEmpty());
        loc.remove("steps");
        loc["mfa_enabled"] = false;
        reply["configs"] = QJsonArray{loc};
        QVERIFY(!store.Apply(id, device, reply).isEmpty());
        QCOMPARE(store.Load(id), saved);
    }

    void wireGuard() {
        QJsonObject endpoint;
        QCOMPARE(Defguard::prepareEndpoint(device, location, endpoint), QString());
        QCOMPARE(endpoint.value("address").toArray(), (QJsonArray{"10.1.2.3/32", "fd00::2/128"}));
        const auto peer = endpoint.value("peers").toArray().first().toObject();
        QCOMPARE(peer.value("address").toString(), "2001:db8::1");
        QCOMPARE(peer.value("port").toInt(), 51820);
        QCOMPARE(peer.value("allowed_ips").toArray(), (QJsonArray{"10.0.0.0/8", "fd00::/64"}));
        QVERIFY(!peer.contains("pre_shared_key"));
        auto plain = location;
        plain["mfa_enabled"] = false;
        plain["preshared_key"] = key('p');
        auto updated = response;
        updated["configs"] = QJsonArray{plain};
        QCOMPARE(store.Apply(id, device, updated), QString());
        const auto saved = Defguard::selectedLocation(store.Load(id), "2");
        QCOMPARE(Defguard::prepareEndpoint(device, saved, endpoint), QString());
        QCOMPARE(endpoint.value("peers").toArray().first().toObject().value("pre_shared_key").toString(), key('p'));
    }

    void policies() {
        auto info = instance;
        info["mfa_user_state"] = QJsonObject{};
        device["instance"] = info;
        auto loc = location;
        QVERIFY(!Defguard::policyError(device, loc).isEmpty()); // MFA with no steps
        const QJsonObject method{{"method", 0}, {"configured", true}};
        loc["steps"] = QJsonArray{QJsonObject{{"methods", QJsonArray{method}}}};
        QVERIFY(Defguard::policyError(device, loc).isEmpty());
        QVERIFY(Defguard::requiresMfa(loc));
        QVERIFY(!Defguard::policyError(identity, loc).isEmpty()); // no downgrade to legacy
        loc["posture_check_required"] = true;
        QVERIFY(!Defguard::policyError(device, loc).isEmpty());
        loc["posture_check_required"] = false;
        loc["service_location_mode"] = 2;
        QVERIFY(!Defguard::policyError(device, loc).isEmpty());
        info["client_traffic_policy"] = 2;
        device["instance"] = info;
        QVERIFY(!Defguard::policyError(device, {}).isEmpty());
    }

    void staleRefresh() {
        auto stale = device;
        auto next = response;
        next["token"] = "poll-2";
        QCOMPARE(store.Apply(id, device, next), QString());
        QVERIFY(!store.Apply(id, stale, response).isEmpty());
        auto other = identity;
        QVERIFY(!store.Apply(id, other, response).isEmpty());
        QCOMPARE(store.Load(id), device);
    }

    void legacyFiles() {
        QTemporaryDir legacy;
        QVERIFY(legacy.isValid());
        const auto path = legacy.filePath(id + ".json");
        auto raw = device;
        raw["recovery_codes"] = "do not import";
        auto loc = location;
        loc["preshared_key"] = key('s');
        raw["configs"] = QJsonArray{loc};
        QVERIFY(putFile(path, QJsonDocument(raw).toJson()));
        const auto broken = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto brokenPath = legacy.filePath(broken + ".json");
        QVERIFY(putFile(brokenPath, "not-json"));
#ifndef Q_OS_WIN
        const auto link = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(QFile::link(path, legacy.filePath(link + ".json")));
#endif
        QVERIFY(store.Forget(id));
        QVERIFY(store.MigrateLegacy(legacy.path(), true));
        QVERIFY(store.Ids().isEmpty()); // a different -appdata directory
        QVERIFY(QFileInfo::exists(path));
        const auto reference = QJsonDocument(QJsonObject{{"credential_id", id}}).toJson();
        db.execThrow("INSERT INTO profiles VALUES (1,'defguard',?)", reference.toStdString());
        QVERIFY(store.MigrateLegacy(legacy.path(), true));
        QCOMPARE(store.Ids(), QStringList{id});
        QCOMPARE(store.Load(id), device);
        QVERIFY(!QFileInfo::exists(path));
        db.read("SELECT device_json FROM defguard_devices", [&](SQLite::Statement &row) {
            const auto value = QByteArray(row.getColumn(0).getText());
            QVERIFY(!value.contains("do not import") && !value.contains(key('s').toLatin1()));
        });

        // A newer credential in the database wins. Conflicting and invalid files stay available.
        raw["token"] = "outdated";
        QVERIFY(putFile(path, QJsonDocument(raw).toJson()));
        QVERIFY(store.MigrateLegacy(legacy.path(), false));
        QCOMPARE(store.Ids(), QStringList{id});
        QCOMPARE(store.Load(id), device);
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(QFileInfo::exists(brokenPath));
    }

    void failedMigrationKeepsFile() {
        QTemporaryDir legacy;
        QVERIFY(legacy.isValid());
        const auto path = legacy.filePath(id + ".json");
        QVERIFY(putFile(path, QJsonDocument(device).toJson()));
        Configs::Database target(dir.filePath("sealed.db").toStdString());
        Configs::DefguardDevicesRepo sealed(target);
        target.Seal();
        QVERIFY(!sealed.MigrateLegacy(legacy.path(), false));
        QVERIFY(sealed.Ids().isEmpty());
        QVERIFY(QFileInfo::exists(path));
    }

    void backupAndRestore() {
        auto other = location;
        other["network_id"] = 3;
        other["mfa_enabled"] = false;
        other["preshared_key"] = key('p');
        auto refresh = response;
        refresh["configs"] = QJsonArray{location, other};
        refresh["token"] = "latest-token";
        QCOMPARE(store.Apply(id, device, refresh), QString());
        const auto reference = QJsonDocument(QJsonObject{{"type", "defguard"}, {"credential_id", id}, {"location_id", "2"}}).toJson();
        db.execThrow("INSERT INTO profiles VALUES (1,'defguard',?)", reference.toStdString());
        const Configs::BackupParts profiles{.profiles = true};
        const Configs::BackupParts settings{.settings = true};
        const auto with = dir.filePath("profiles.db");
        const auto without = dir.filePath("settings.db");
        const auto pendingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto pending = identity;
        QCOMPARE(store.Apply(pendingId, pending, response, Configs::DefguardDevicesRepo::Update::PendingActivation),
                 QString());
        db.backupSelective(with.toStdString(), profiles);
        db.backupSelective(without.toStdString(), settings);
        QFile excluded(without);
        QVERIFY(excluded.open(QIODevice::ReadOnly));
        const auto bytes = excluded.readAll();
        excluded.close();
        QVERIFY(!bytes.contains(key('c').toLatin1()) && !bytes.contains(key('p').toLatin1()) && !bytes.contains("latest-token"));
        SQLite::Database snapshot(without.toStdString(), SQLite::OPEN_READONLY);
        QCOMPARE(snapshot.execAndGet("SELECT COUNT(*) FROM defguard_devices").getInt(), 0);

        Configs::Database target(dir.filePath("restored.db").toStdString());
        createProfileTables(target);
        Configs::DefguardDevicesRepo restored(target);
        target.restoreSelective(with.toStdString(), profiles, {}, false);
        QCOMPARE(restored.Load(id), device);
        QCOMPARE(restored.Load(pendingId), pending);
        QVERIFY(Defguard::activationPending(restored.Load(pendingId)));
        QString credential;
        target.read("SELECT outbound_json FROM profiles WHERE id = 1", [&](SQLite::Statement &row) {
            credential = QJsonDocument::fromJson(row.getColumn(0).getText()).object().value("credential_id").toString();
        });
        QCOMPARE(credential, id);
        target.restoreSelective(without.toStdString(), settings, {}, false);
        QCOMPARE(restored.Load(id), device);
        // Before device storage was introduced a profile backup had no such table.
        {
            SQLite::Database old(with.toStdString(), SQLite::OPEN_READWRITE);
            old.exec("DROP TABLE defguard_devices");
        }
        target.restoreSelective(with.toStdString(), profiles, {}, false);
        QCOMPARE(restored.Load(id), device);
    }

    void forget() {
        QVERIFY(store.Ids().contains(id));
        QVERIFY(!store.Forget("../" + id));
        QVERIFY(store.Load("../" + id).isEmpty());
        QVERIFY(store.Forget(id));
        QVERIFY(store.Load(id).isEmpty());
        QVERIFY(!store.Ids().contains(id));
        QVERIFY(!store.Apply(id, device, response).isEmpty()); // late poll cannot undo removal
        QVERIFY(store.Load(id).isEmpty());
    }
};

QTEST_GUILESS_MAIN(DeviceTest)
#include "device_test.moc"
