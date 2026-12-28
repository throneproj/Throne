#include "include/ui/mainwindow.h"

#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/engine/connection/ConnectionManager.h"

int MainWindow::get_profile_to_start() {
    qsizetype selectedRows = 0;
    QModelIndex selected;
    if (const auto *selection = ui->profilesTableView->selectionModel()) {
        // The view selects whole rows and the ranges never overlap, so their heights add up to the row count.
        for (const auto &range : selection->selection()) {
            selectedRows += range.height();
            if (selectedRows > 1) break;
            selected = range.topLeft();
        }
    }
    if (selectedRows == 1) {
        return selected.data(ProfilesTableModel::ProfileIdRole).toInt();
    }
    if (selectedRows == 0) {
        if (connection()->lastProfileId() >= 0 && Configs::dataManager->profilesRepo->GetProfile(connection()->lastProfileId()) != nullptr) {
            return connection()->lastProfileId();
        }
        const int lastConnectedId = Configs::dataManager->settingsRepo->last_connected_id;
        if (lastConnectedId >= 0 && Configs::dataManager->profilesRepo->GetProfile(lastConnectedId) != nullptr) {
            return lastConnectedId;
        }
        const auto currentGroup = Configs::dataManager->groupsRepo->CurrentGroup();
        if (currentGroup) {
            const auto profiles = currentGroup->DisplayedProfiles();
            if (!profiles.isEmpty()) {
                const int firstId = profiles.first();
                if (Configs::dataManager->profilesRepo->GetProfile(firstId) != nullptr) {
                    return firstId;
                }
            }
        }
    }
    return -1;
}

void MainWindow::profile_start(int _id) {
    if (_id < 0) _id = get_profile_to_start();
    if (select_mode && !Configs::dataManager->settingsRepo->prepare_exit && _id >= 0 &&
        Configs::dataManager->profilesRepo->GetProfile(_id) != nullptr) {
        finish_select_mode(_id);
        return;
    }
    connection()->start(StartRequest{_id});
}

void MainWindow::profile_stop(bool crash, bool block, bool manual, bool interactive) {
    connection()->stop({crash, block, manual, interactive});
}

std::shared_ptr<Configs::Profile> MainWindow::runningSnapshot() const {
    return connection()->runningSnapshot();
}

void MainWindow::toggle_connection() {
    const auto state = connection()->connectionState();
    if (select_mode || state == ConnectionState::Stopping) return;
    if (state == ConnectionState::Connecting || runningSnapshot() != nullptr) {
        profile_stop(false, false, true);
        return;
    }
    profile_start(connection()->resolveLastProfile());
}
