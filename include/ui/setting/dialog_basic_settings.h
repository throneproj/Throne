#pragma once

#include <QDialog>
#include <QFont>
#include <QJsonObject>
#include <QTimer>
#include <memory>
#include "ui_dialog_basic_settings.h"
#include "include/database/SettingsValues.h"
#include "include/engine/EditLocks.h"
#include "include/engine/services/WebDavBackup.h"

namespace Ui {
    class DialogBasicSettings;
}

namespace Validation {
    class Form;
}

class ServiceCheckSelector;

class DialogBasicSettings : public QDialog {
    Q_OBJECT

public:
    explicit DialogBasicSettings(QWidget *parent = nullptr);
    void setupCategoryNav();

    ~DialogBasicSettings();

    void rebuildConnectionTab();

protected:
    void resizeEvent(QResizeEvent *event) override;

public:

    // Widgets this platform or installation does not offer: the dialog hides them and the settings search skips them.
    static QList<QWidget *> UnavailableWidgets(const Ui::DialogBasicSettings *ui);

public slots:

    void accept() override;

    void done(int r) override;

private:
    Ui::DialogBasicSettings *ui;

    Validation::Form *form = nullptr;

    Engine::EditLock settingsLock{Engine::EditTarget::Settings};

    Configs::SettingsValues snapshot_;

    ServiceCheckSelector *serviceChecks_ = nullptr;

    void bindValidation();

    void refreshUrlSchemeStatus();

    void downloadXrayGeoAsset(const QString &url, const QString &fileName);

    void rememberGeoAssetUrl(QComboBox *combo, const QString &url, QStringList &history);

    // Inspect, choose the parts, apply and restart; fallbackDeviceName names the creator when the archive does not.
    void restoreBackupFile(const QString &filePath, const QString &fallbackDeviceName);

    struct WebDavChooser;

    // A WebDAV worker is running; the backup buttons refuse to start anything else meanwhile.
    bool webDavBusy = false;

    bool webDavReady(const QString &title);

    void showWebDavSettings();

    // A null chooser opens one with the list; otherwise the open one is refilled and notice joins its note.
    void loadWebDavBackups(const std::shared_ptr<WebDavChooser> &chooser, const QString &notice = {});

    void showWebDavBackups(const QList<Engine::WebDavBackup::Entry> &entries, const QString &indexWarning);

    void fillWebDavChooser(WebDavChooser &chooser, const QList<Engine::WebDavBackup::Entry> &entries, const QString &note);

    void restoreWebDavBackup(const std::shared_ptr<WebDavChooser> &chooser);

    void deleteWebDavBackup(const std::shared_ptr<WebDavChooser> &chooser);

    struct {
        QString custom_inbound;
        // What the log font boxes showed on open; left untouched, an unset family/size keeps following its default.
        QString shownLogFontFamily;
        int shownLogFontSize = 0;
        // Previewed live and committed only by OK; any other close restores the look the window opened with.
        QString theme;
        QString font;
        int font_size = 0;
        QString openTheme;
        QFont openFont;
    } CACHE;

private slots:
    void on_backup_create_clicked();
    void on_backup_restore_clicked();
    void on_webdav_settings_clicked();
    void on_webdav_upload_clicked();
    void on_webdav_restore_clicked();
    void on_xray_geoip_download_clicked();
    void on_xray_geosite_download_clicked();
};