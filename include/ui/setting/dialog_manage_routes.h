#pragma once

#include <QDialog>
#include <QMenu>
#include <QSet>

#include <atomic>

#include "include/database/SettingsValues.h"
#include "include/engine/EditLocks.h"
#include "include/global/Configs.hpp"
#include "include/ui/setting/RouteItem.h"
#include "include/ui/utils/ValidationForm.h"
#include "ui_dialog_manage_routes.h"
#include "include/database/entities/RouteProfile.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class DialogManageRoutes;
}
QT_END_NAMESPACE

class DialogManageRoutes : public QDialog {
    Q_OBJECT

public:
    explicit DialogManageRoutes(QWidget *parent = nullptr);

    ~DialogManageRoutes() override;

    // For import prompts: those servers would see every query made while the profile is in use.
    static QString DnsNote(const Configs::RouteDns& dns);

private:
    Ui::DialogManageRoutes *ui;

    Validation::Form* form = nullptr;

    Engine::EditLock settingsLock{Engine::EditTarget::Settings};
    Engine::EditLock routesLock{Engine::EditTarget::Routes};

    Configs::SettingsValues snapshot_;

    RouteItem* routeChainWidget;

    void reloadProfileItems();

    void syncRouteChecks(QListWidgetItem *changed);

    void applyImportedProfile(const std::shared_ptr<Configs::RouteProfile>& profile, bool wasOldArray);

    bool tryImportRemoteRoutesLink(const QString& text);

    void updateRemoteProfiles(const QList<std::shared_ptr<Configs::RouteProfile>>& profiles);

    // routeUpdateRunning is UI-thread only; the worker polls the run's cancel flag, which outlives the window.
    bool routeUpdateRunning = false;
    std::shared_ptr<std::atomic<bool>> routeUpdateCancel;

    QList<std::shared_ptr<Configs::RouteProfile>> chainList;

    // Saved profiles removed from the list, deleted on OK.
    QList<int> removedIds;

    // Saved profiles replaced by an edit or a remote update, saved on OK; new ones (id < 0) are saved anyway.
    QSet<int> editedIds;

    std::shared_ptr<Configs::RouteProfile> currentRoute;

    int tooltipID = 0;

    void show_predefined_dns_editor();

    void show_dns_advanced_editor();

    void show_dns_object_editor();

    void show_warp_advanced_editor();

    void generate_warp_config();

    void generate_amnezia_packets();

    QStringList warpAmneziaPackets;
    QString warpAmneziaError;
    bool warpAmneziaPending = false;

    struct DnsAdvancedDraft {
        int cache_capacity;
        bool disable_cache;
        bool disable_expire;
        bool persist_cache;
        bool reverse_mapping;
        bool optimistic;
        QString optimistic_timeout;
        QString query_timeout;
    };

    // Untrimmed field text as WARP Advanced shows it; accept() trims and splits it.
    struct WarpAdvancedDraft {
        QString private_key;
        QString public_key;
        QString reserved;
        QString masque_private_key;
        QString masque_peer_public_key;
        QString masque_sni;
        int masque_http_mode = 0;
    };

    // Held until accept() so the popups can be cancelled without touching the settings.
    bool predefined_dns_enabled = true;
    QString predefined_dns_text;
    DnsAdvancedDraft dns_advanced{};
    QString dns_object_text;
    WarpAdvancedDraft warp_advanced{};

    QShortcut* deleteShortcut;
public slots:
    void accept() override;

    void on_new_route_clicked();

    void on_export_route_clicked();

    void on_import_route_clicked();

    void on_clone_route_clicked();

    void on_edit_route_clicked();

    void on_delete_route_clicked();

    void on_update_route_clicked();
};
