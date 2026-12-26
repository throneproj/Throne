#include "include/configs/DefguardAuth.h"
#include "include/configs/DefguardDevice.h"
#include "include/database/Database.h"
#include "include/database/DefguardDevicesRepo.h"
#include "include/ui/profile/defguard_enrollment.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QJsonArray>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

namespace {
    using DefguardUI::Enrollment;
    using DefguardAuth::Reply;

    const QString proxy = "https://edge.example.org";
    const QString token = "test-enrollment-token";
    const QString password = "TestPassword1!";

    QString key(char c) { return QString::fromLatin1(QByteArray(32, c).toBase64()); }

    // Only the helper transport is replaced. The UI, response validation and
    // pending/activated transitions use the same device store as the client.
    struct Edge {
        QJsonObject user{{"is_active", true}, {"enrolled", false}, {"device_names", QJsonArray{}}};
        QJsonObject instance{{"id", "example"}, {"username", "alice"}, {"enterprise_enabled", false}};
        QJsonObject settings{{"mfa_required", true}, {"smtp_configured", true}};
        QJsonObject device;
        QStringList operations;
        QString activationError;
        bool rejectName = false;
        QJsonValue activatedPassword;
        QString mfaMethod;

        Reply operator()(const QString &op, const QString &url, const QJsonObject &data, const QString &cookie) {
            operations << op;
            if (op == "keygen")
                return {QJsonObject{{"public_key", key('p')}, {"private_key", key('k')}}};
            if (url != proxy) QTest::qFail("Wrong Edge URL", __FILE__, __LINE__);
            if (op == "enrollment_start") {
                if (data.value("token") != token) QTest::qFail("Wrong one-time token", __FILE__, __LINE__);
                return {QJsonObject{{"user", user}, {"instance", instance}, {"settings", settings}}, "session"};
            }
            if (cookie != "session") QTest::qFail("Lost enrollment session", __FILE__, __LINE__);
            if (op == "enrollment_create_device" || op == "enrollment_network_info") {
                if (data.value("pubkey") != key('p')) QTest::qFail("Wrong device key", __FILE__, __LINE__);
                if (op == "enrollment_create_device") {
                    if (rejectName) {
                        rejectName = false;
                        return {{}, {}, "Conflict", 409, "name_taken"};
                    }
                    device = {{"id", 7}, {"pubkey", key('p')}, {"name", data.value("name")}};
                }
                QJsonObject location{{"network_id", 1}, {"network_name", "Office"}, {"pubkey", key('s')},
                                     {"assigned_ip", "10.0.0.2"}, {"allowed_ips", "10.0.0.0/24"},
                                     {"endpoint", "vpn.example.org:51820"}, {"mfa_enabled", true}};
                if (instance.contains("mfa_user_state")) {
                    const QJsonObject method{{"method", 0}, {"configured", true}};
                    location["steps"] = QJsonArray{QJsonObject{{"methods", QJsonArray{method}}}};
                }
                return {QJsonObject{{"device", device}, {"instance", instance}, {"configs", QJsonArray{location}}}};
            }
            if (op == "enrollment_register_mfa_start") {
                mfaMethod = data.value("method").toString();
                return mfaMethod == "Totp" ? Reply{QJsonObject{{"totp_secret", "demo-secret"}}} : Reply{};
            }
            if (op == "enrollment_register_mfa_finish") {
                if (data.value("method") != mfaMethod) QTest::qFail("Wrong MFA method", __FILE__, __LINE__);
                if (data.value("code") != "001234") return {{}, {}, "Bad code", 400, "invalid_code"};
                return {QJsonObject{{"recovery_codes", QJsonArray{"recovery-one", "recovery-two"}}}};
            }
            if (op == "enrollment_activate_user") {
                activatedPassword = data.value("password");
                if (!activationError.isEmpty()) return {{}, {}, "Activation failed", 400, activationError};
                return {};
            }
            QTest::qFail(qPrintable(op), __FILE__, __LINE__);
            return {{}, {}, "Unexpected operation"};
        }
    };

    template<typename T = QLineEdit>
    T *field(Enrollment &form, const QString &name) {
        for (auto *widget : form.findChildren<T *>(name)) {
            if (widget->isVisibleTo(&form)) return widget;
        }
        return nullptr;
    }

    void start(Enrollment &form, bool invite, const QString &resumeId = {}) {
        form.start(resumeId);
        form.resize(form.parentWidget()->size());
        form.show();
        QVERIFY(form.isVisible() && !form.isWindow());
        auto *edge = field(form, "dgProxy");
        auto *oneTime = field(form, "dgToken");
        auto *name = field(form, "dgDeviceName");
        auto *purpose = field<QComboBox>(form, "dgPurpose");
        QVERIFY(edge && oneTime && name && purpose);
        QCOMPARE(oneTime->echoMode(), QLineEdit::Password);
        QVERIFY(!form.canAdvance());
        if (resumeId.isEmpty()) {
            edge->setText("http://edge.example.org");
            name->setText("Laptop");
        } else {
            QVERIFY(edge->isReadOnly() && name->isReadOnly());
            QCOMPARE(edge->text(), proxy);
            QCOMPARE(name->text(), "Laptop");
        }
        purpose->setCurrentIndex(invite ? 1 : 0);
        oneTime->setText(token);
        if (resumeId.isEmpty()) {
            QVERIFY(!form.canAdvance());
            edge->setText(proxy);
        }
        QVERIFY(form.canAdvance());
        form.advance();
    }

    void enterPassword(Enrollment &form, const QString &value) {
        auto *first = field(form, "dgPassword");
        auto *second = field(form, "dgPasswordConfirmation");
        QVERIFY(first && second);
        QCOMPARE(first->echoMode(), QLineEdit::Password);
        QCOMPARE(second->echoMode(), QLineEdit::Password);
        first->setText("weak");
        second->setText("weak");
        QVERIFY(!form.canAdvance());
        first->setText(value);
        QVERIFY(!form.canAdvance());
        second->setText(value);
        QVERIFY(form.canAdvance());
        form.advance();
    }
} // namespace

class EnrollmentTest : public QObject {
    Q_OBJECT
    Configs::Database db{":memory:"};
    Configs::DefguardDevicesRepo store{db};
    QWidget editor;
    QStringList dialogs;

    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() == QEvent::Show) {
            if (auto *dialog = qobject_cast<QDialog *>(object)) {
                dialogs << dialog->metaObject()->className();
                // A stray exec() must fail the test without hanging CI.
                QTimer::singleShot(0, dialog, &QDialog::reject);
            }
        }
        return false;
    }

private slots:
    void initTestCase() {
        editor.resize(552, 550);
        editor.show();
    }

    void init() {
        db.execThrow("DELETE FROM defguard_devices");
        dialogs.clear();
        qApp->installEventFilter(this);
    }
    void cleanup() {
        qApp->removeEventFilter(this);
        QVERIFY2(dialogs.isEmpty(), qPrintable(dialogs.join(", ")));
    }

    void duplicateAndConcurrentNameConflict() {
        Edge edge;
        edge.user["enrolled"] = true;
        edge.user["device_names"] = QJsonArray{"Laptop"};
        Enrollment form(store, std::ref(edge), &editor);
        QSignalSpy done(&form, &Enrollment::finished);
        start(form, false);
        QCOMPARE(edge.operations, QStringList{"enrollment_start"});
        auto *name = field(form, "dgDeviceName");
        QVERIFY(name);
        QCOMPARE(name->text(), "Laptop-2");
        QVERIFY(form.canAdvance() && form.canBack());
        QSignalSpy changes(&form, &Enrollment::changed);
        for (const auto *bad : {"Laptop", "  lApToP  ", "   "}) {
            name->setText(bad);
            QVERIFY(!form.canAdvance());
            form.advance();
        }
        QVERIFY(!changes.isEmpty());
        QCOMPARE(edge.operations, QStringList{"enrollment_start"});
        name->setText("  Desktop  ");
        edge.rejectName = true; // Another client claimed it after enrollment_start.
        QVERIFY(form.canAdvance());
        form.advance();
        QVERIFY(done.isEmpty() && store.Ids().isEmpty());
        name = field(form, "dgDeviceName");
        QVERIFY(name);
        QCOMPARE(name->text(), "Desktop-2");
        QVERIFY(form.canAdvance());
        form.advance();
        QCOMPARE(done.size(), 1);
        QCOMPARE(store.Ids(), QStringList{done.first()[0].toString()});
        QCOMPARE(edge.device.value("name").toString(), "Desktop-2");
        QCOMPARE(edge.operations, (QStringList{"enrollment_start", "keygen", "enrollment_create_device",
                                               "keygen", "enrollment_create_device"}));
    }

    void backDoesNotRegisterOrKeepToken() {
        Edge edge;
        Enrollment form(store, std::ref(edge), &editor);
        start(form, false);
        QVERIFY(form.canBack());
        form.back();
        auto *oneTime = field(form, "dgToken");
        QVERIFY(oneTime && oneTime->text().isEmpty());
        QVERIFY(!form.canAdvance());
        QCOMPARE(edge.operations, QStringList{"enrollment_start"});
        QVERIFY(store.Ids().isEmpty());
    }

    void clientActivationAndReuse() {
        Edge edge;
        Enrollment form(store, std::ref(edge), &editor);
        QSignalSpy done(&form, &Enrollment::finished);
        start(form, false); // Active account with unfinished enrollment.
        form.advance();
        QCOMPARE(done.size(), 1);
        const auto id = done.takeFirst().first().toString();
        QVERIFY(store.Load(id).value("enrollment_mfa_required").toBool());

        edge.user["enrolled"] = true;
        edge.user["device_names"] = QJsonArray{"Laptop"};
        start(form, true); // An invitation for an already active user is also device-only.
        QVERIFY(form.canAdvance());
        form.advance();
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().first().toString(), id);
        QCOMPARE(store.Ids(), QStringList{id});
        QCOMPARE(edge.operations, (QStringList{"enrollment_start", "keygen", "enrollment_create_device",
                                               "enrollment_start", "enrollment_network_info"}));
    }

    void emailAndRecovery_data() {
        QTest::addColumn<bool>("failed");
        QTest::newRow("activated") << false;
        QTest::newRow("expired-after-mfa") << true;
    }

    void emailAndRecovery() {
        QFETCH(bool, failed);
        Edge edge;
        if (failed) edge.activationError = "invalid_session";
        Enrollment form(store, std::ref(edge), &editor);
        QSignalSpy done(&form, &Enrollment::finished);
        start(form, true);
        form.advance();
        QVERIFY(store.Ids().isEmpty());
        enterPassword(form, password);
        QCOMPARE(store.Ids().size(), 1);
        const auto id = store.Ids().first();
        QVERIFY(Defguard::activationPending(store.Load(id)));
        auto *email = field<QRadioButton>(form, "dgEmail");
        QVERIFY(email);
        email->click();
        form.advance();
        QCOMPARE(edge.mfaMethod, "Email");
        QVERIFY(!field(form, "dgSecret"));
        auto *code = field(form, "dgCode");
        QVERIFY(code);
        QCOMPARE(code->echoMode(), QLineEdit::Password);
        code->setText("000000");
        form.advance();
        QVERIFY(!form.canAdvance());
        QVERIFY(!edge.operations.contains("enrollment_activate_user"));
        code = field(form, "dgCode");
        QVERIFY(code && code->text().isEmpty());
        code->setText("001234");
        form.advance();
        QCOMPARE(edge.operations.count("enrollment_register_mfa_start"), 1);
        QCOMPARE(edge.activatedPassword.toString(), password);
        auto *codes = field<QPlainTextEdit>(form, "dgRecoveryCodes");
        QVERIFY(codes && codes->isReadOnly());
        QVERIFY(form.showingCodes() && !form.canBack());
        QVERIFY(codes->toPlainText().contains("recovery-one"));
        QVERIFY(codes->toPlainText().contains("recovery-two"));
        QVERIFY(done.isEmpty());
        form.advance();
        QVERIFY(!form.showingCodes() && !field<QPlainTextEdit>(form, "dgRecoveryCodes"));
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first()[0].toString(), id);
        QCOMPARE(!done.first()[1].toString().isEmpty(), failed);
        QCOMPARE(Defguard::activationPending(store.Load(id)), failed);
        db.read("SELECT device_json FROM defguard_devices", [](SQLite::Statement &row) {
            const auto saved = QString::fromUtf8(row.getColumn(0).getText());
            for (const auto &secret : QStringList{password, token, "001234", "recovery-one", "session"})
                QVERIFY(!saved.contains(secret));
        });
    }

    void replacementNeedsConsent_data() {
        QTest::addColumn<bool>("smtp");
        QTest::newRow("totp-only") << false;
        QTest::newRow("totp-or-email") << true;
    }

    void replacementNeedsConsent() {
        QFETCH(bool, smtp);
        Edge edge;
        edge.user["password_management_disabled"] = true;
        edge.settings["smtp_configured"] = smtp;
        edge.instance["mfa_user_state"] = QJsonObject{{"configured_methods", QJsonArray{0}}};
        Enrollment form(store, std::ref(edge), &editor);
        start(form, true);
        form.advance();
        auto *replace = field<QCheckBox>(form, "dgReplaceTotp");
        auto *email = field<QRadioButton>(form, "dgEmail");
        auto *totp = field<QRadioButton>(form, "dgTotp");
        QVERIFY(replace && totp);
        QCOMPARE(email != nullptr, smtp);
        QVERIFY(!form.canAdvance());
        if (smtp) {
            email->click();
            QVERIFY(form.canAdvance());
        }
        totp->click();
        QVERIFY(totp->isChecked());
        QVERIFY(!form.canAdvance());
        replace->click();
        QVERIFY(form.canAdvance());
        form.advance();
        QCOMPARE(edge.mfaMethod, "Totp");
        auto *secret = field(form, "dgSecret");
        QVERIFY(secret && secret->isReadOnly());
        QCOMPARE(secret->text(), "demo-secret");
        auto *code = field(form, "dgCode");
        QVERIFY(code);
        code->setText("001234");
        form.advance();
        QCOMPARE(edge.operations.last(), "enrollment_activate_user");
        QVERIFY(edge.activatedPassword.isNull());
        QVERIFY(field<QPlainTextEdit>(form, "dgRecoveryCodes"));
    }

    void retryPasswordWithoutRecreatingDevice_data() {
        QTest::addColumn<bool>("mfa");
        QTest::newRow("password-only") << false;
        QTest::newRow("codes-before-retry") << true;
    }

    void retryPasswordWithoutRecreatingDevice() {
        QFETCH(bool, mfa);
        Edge edge;
        edge.settings["mfa_required"] = mfa;
        edge.settings["smtp_configured"] = false;
        edge.activationError = "weak_password";
        Enrollment form(store, std::ref(edge), &editor);
        QSignalSpy done(&form, &Enrollment::finished);
        start(form, true);
        form.advance();
        enterPassword(form, password);
        if (mfa) {
            auto *code = field(form, "dgCode");
            QVERIFY(code);
            code->setText("001234");
            form.advance();
            // Codes must be available even if the user abandons password retry.
            QVERIFY(form.showingCodes());
            form.advance();
        }
        QVERIFY(!form.canBack());
        QVERIFY(done.isEmpty());
        QCOMPARE(store.Ids().size(), 1);
        QVERIFY(Defguard::activationPending(store.Load(store.Ids().first())));
        edge.activationError.clear();
        enterPassword(form, "AnotherTestPassword2!");
        QCOMPARE(done.size(), 1);
        QCOMPARE(edge.activatedPassword.toString(), "AnotherTestPassword2!");
        QCOMPARE(edge.operations.count("enrollment_create_device"), 1);
        QCOMPARE(edge.operations.count("enrollment_activate_user"), 2);
        QCOMPARE(edge.operations.count("enrollment_register_mfa_finish"), mfa ? 1 : 0);
        QVERIFY(!Defguard::activationPending(store.Load(store.Ids().first())));
    }

    void resumeInterruptedInvitation() {
        Edge edge;
        edge.user["password_management_disabled"] = true;
        {
            Enrollment form(store, std::ref(edge), &editor);
            start(form, true);
            form.advance();
            QVERIFY(field<QRadioButton>(form, "dgEmail"));
        } // Close the editor during MFA setup.
        QCOMPARE(store.Ids().size(), 1);
        const auto id = store.Ids().first();
        const auto saved = store.Load(id);
        QVERIFY(Defguard::activationPending(saved));

        edge.instance["username"] = "another-user";
        Enrollment resumed(store, std::ref(edge), &editor);
        start(resumed, true, id);
        QCOMPARE(edge.operations.last(), "enrollment_start");
        QVERIFY(!resumed.canAdvance());
        QCOMPARE(store.Load(id), saved);
        edge.instance["username"] = "alice";
        edge.user["device_names"] = QJsonArray{"Laptop"};
        edge.settings["smtp_configured"] = false;
        start(resumed, true, id);
        resumed.advance();
        QCOMPARE(edge.operations.count("enrollment_network_info"), 1);
        QCOMPARE(edge.operations.count("enrollment_create_device"), 1);
        QCOMPARE(edge.mfaMethod, "Totp");
        auto *code = field(resumed, "dgCode");
        QVERIFY(code);
        code->setText("001234");
        resumed.advance();
        resumed.advance();
        QCOMPARE(store.Ids(), QStringList{id});
        QVERIFY(!Defguard::activationPending(store.Load(id)));
        QCOMPARE(store.Load(id).value("private_key"), saved.value("private_key"));
    }
};

QTEST_MAIN(EnrollmentTest)
#include "enrollment_test.moc"
