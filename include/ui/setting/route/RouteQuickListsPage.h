#pragma once

#include <QList>
#include <QWidget>

#include <memory>

#include "include/database/entities/RouteProfile.h"
#include "include/ui/utils/ValidationForm.h"

class QuickListEditor;

// The Quick lists tab: Direct, Proxy, Block and Bypass WARP side by side, each editing its list's first run.
class RouteQuickListsPage : public QWidget {
    Q_OBJECT

public:
    // Edits profile->Rules in place, as the Rules tab does; QuickLists::EnsureLists gives every list a run.
    explicit RouteQuickListsPage(std::shared_ptr<Configs::RouteProfile> profile, QWidget* parent = nullptr);
    ~RouteQuickListsPage() override;

    // Binds each list to its first run again after the current event; a hidden page waits until it is shown.
    void scheduleRefresh();

    // Runs a scheduled refresh now.
    void flush();

    // Text a list rejected, for the dialog's Form. Entries being edited are put back first.
    QList<Validation::FormIssue> issues();

signals:
    // Entries were added or removed here; sent from the deferred refresh.
    void changed();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void rebind();

    std::shared_ptr<Configs::RouteProfile> profile;
    // In QuickListOrder().
    QList<QuickListEditor*> editors;
    bool refreshQueued = false;
    bool edited = false;
    bool stale = false;
};
