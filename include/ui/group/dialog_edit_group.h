#pragma once

#include <QDialog>
#include <QList>
#include <optional>
#include <utility>
#include "ui_dialog_edit_group.h"
#include "include/database/entities/Group.h"
#include "include/engine/EditLocks.h"

class QComboBox;

namespace Validation {
    class Form;
}

QT_BEGIN_NAMESPACE
namespace Ui {
    class DialogEditGroup;
}
QT_END_NAMESPACE

class DialogEditGroup : public QDialog {
    Q_OBJECT

public:
    explicit DialogEditGroup(const std::shared_ptr<Configs::Group> &ent, QWidget *parent = nullptr);

    ~DialogEditGroup() override;

    void StartAsSubscription();

    // The accepted edit changed the routing profile or a proxy the running profiles of this group are built with.
    [[nodiscard]] bool RestartNeeded() const { return restartNeeded; }

    // The accepted edit changed the profile filters of an existing subscription, which apply only when it is fetched again.
    [[nodiscard]] bool RefreshNeeded() const { return refreshNeeded; }

private:
    Ui::DialogEditGroup *ui;

    std::shared_ptr<Configs::Group> ent;

    std::optional<Engine::EditLock> editLock;

    // The box always lists the loaded profile; the popup holds only the first ones offered, the completer finds all.
    struct ProxyBox {
        QComboBox *combo = nullptr;
        int loaded = -1;
        QList<std::pair<int, QString>> offered;
    };

    ProxyBox frontProxy;
    ProxyBox landingProxy;

    int loadedRoute = -1;

    Configs::SubscriptionOptions subOptions;

    bool restartNeeded = false;

    bool refreshNeeded = false;

    Validation::Form *form = nullptr;

    void setupProxyBox(ProxyBox &box);

    // -1 for none, empty when the text names no profile.
    [[nodiscard]] std::optional<int> pickedProxy(const ProxyBox &box) const;

    [[nodiscard]] static QString get_proxy_name(int id);

private slots:

    void accept() override;
};
