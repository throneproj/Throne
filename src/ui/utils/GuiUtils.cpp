#include "include/ui/utils/GuiUtils.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>

#include <algorithm>

#include "include/configs/common/TLS.h"
#include "include/database/DatabaseManager.h"
#include "include/database/GroupsRepo.h"
#include "include/engine/EngineTr.h"
#include "include/engine/Lifecycle.h"
#include "include/engine/services/GroupService.h"

void DeleteGroupInteractive(QWidget *parent, std::shared_ptr<Configs::Group> group) {
    const auto title = MainWindowTr::tr("Delete group");
    const auto allowed = [&] {
        const auto refusal = Engine::GroupService::CheckDelete(group->id);
        if (refusal) MessageBoxWarning(title, GroupDeleteRefusalText(*refusal));
        return !refusal;
    };
    // The box has to end before the stop: closing parent in the stop's event loop would delete a box still on the stack.
    const auto confirmed = [&] {
        QMessageBox box(QMessageBox::Question, MainWindowTr::tr("Confirmation"),
                        MainWindowTr::tr("Remove %1?").arg(group->name) + HopReferenceWarning(group->Profiles(), group->id),
                        QMessageBox::Yes | QMessageBox::No, parent);
        // The name can come from a server: AutoText would render a tag-like one as HTML.
        box.setTextFormat(Qt::PlainText);
        return box.exec() == QMessageBox::Yes;
    };
    // Checked again before the stop, so a delete refused by now leaves the running profile alone.
    if (!allowed() || !confirmed() || !allowed()) return;
    const auto members = group->Profiles();
    // The running one also while it stops, so that it is gone before its group.
    const auto held = Engine::Lifecycle::HeldProfileIds() << Engine::Lifecycle::RunningProfileId();
    if (std::any_of(held.cbegin(), held.cend(), [&members](int id) { return members.contains(id); }))
        Engine::Lifecycle::StopRunningProfile(false, true, false, true, members);
    if (const auto refusal = Engine::GroupService::Delete(group->id)) MessageBoxWarning(title, GroupDeleteRefusalText(*refusal));
}

QString ImportTargetRefusalText(const Engine::ServiceError &error) {
    if (error.code == QLatin1String("group_archived")) return QObject::tr("This group is archived. Select another group, then import again.");
    if (error.code == QLatin1String("not_found")) return QObject::tr("This group no longer exists.");
    return error.message;
}

QString SettingsApplyErrorText(const Engine::ServiceError &error) {
    if (error.code == QLatin1String("port_conflict"))
        return QObject::tr("Two of these settings would use the same port. Choose a different port, then try again.");
    if (error.code == QLatin1String("exiting")) return QObject::tr("Throne is shutting down, so the settings were not saved.");
    return error.message;
}

namespace {
    // Buttons carry their own mark, and a field with an issue shows that as its tooltip.
    QString fieldToolTip(QLayoutItem *item) {
        if (item != nullptr && item->layout() != nullptr) item = item->layout()->itemAt(0);
        const auto *field = item != nullptr ? item->widget() : nullptr;
        if (field == nullptr || qobject_cast<const QLabel *>(field) || qobject_cast<const QAbstractButton *>(field)
            || field->property("invalid").isValid()) return {};
        return field->toolTip();
    }

    void takeFieldToolTip(QLayoutItem *labelItem, QLayoutItem *fieldItem) {
        auto *label = labelItem != nullptr ? qobject_cast<QLabel *>(labelItem->widget()) : nullptr;
        if (label != nullptr && !label->text().isEmpty() && label->toolTip().isEmpty()) label->setToolTip(fieldToolTip(fieldItem));
    }

    QString markedText(const QString &text) {
        return text.isEmpty() || text.endsWith(QLatin1Char('*')) ? text : text + QLatin1Char('*');
    }
}

void MarkToolTips(QWidget *root) {
    for (auto *layout : root->findChildren<QLayout *>()) {
        if (const auto *form = qobject_cast<QFormLayout *>(layout)) {
            for (int row = 0; row < form->rowCount(); ++row) {
                takeFieldToolTip(form->itemAt(row, QFormLayout::LabelRole), form->itemAt(row, QFormLayout::FieldRole));
            }
        } else if (const auto *grid = qobject_cast<QGridLayout *>(layout)) {
            for (int i = 0; i < grid->count(); ++i) {
                int row, column, rowSpan, columnSpan;
                grid->getItemPosition(i, &row, &column, &rowSpan, &columnSpan);
                takeFieldToolTip(grid->itemAt(i), grid->itemAtPosition(row, column + columnSpan));
            }
        } else if (const auto *box = qobject_cast<QHBoxLayout *>(layout)) {
            for (int i = 0; i + 1 < box->count(); ++i) takeFieldToolTip(box->itemAt(i), box->itemAt(i + 1));
        }
    }
    for (auto *label : root->findChildren<QLabel *>()) {
        if (!label->toolTip().isEmpty()) label->setText(markedText(label->text()));
    }
    for (auto *button : root->findChildren<QAbstractButton *>()) {
        if (button->toolTip().isEmpty() || !(qobject_cast<QCheckBox *>(button) || qobject_cast<QRadioButton *>(button))) continue;
        button->setText(markedText(button->text()));
    }
    for (auto *group : root->findChildren<QGroupBox *>()) {
        if (!group->toolTip().isEmpty()) group->setTitle(markedText(group->title()));
    }
}

void AddTlsFragmentItems(QComboBox *combo) {
    combo->addItem(QObject::tr("Off"), QString());
    combo->addItem(QObject::tr("Segment"), Configs::tlsFragmentSegment);
    combo->addItem(QObject::tr("Disorder"), Configs::tlsFragmentDisorder);
    combo->addItem(QObject::tr("Record"), Configs::tlsFragmentRecord);
}

void InitScrollPage(QScrollArea *scroll) {
    QWidget *contents = scroll->widget();
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->viewport()->setAutoFillBackground(false);
    contents->setAutoFillBackground(false);
    // Nested layouts keep stale size hints until activated.
    for (auto *nested : contents->findChildren<QLayout *>()) nested->activate();
    scroll->setMinimumWidth(contents->minimumSizeHint().width() + scroll->verticalScrollBar()->sizeHint().width() + 2 * scroll->frameWidth());
}

QString HopReferenceWarning(const QList<int> &profileIds, int deletedGroup) {
    const auto refs = Configs::dataManager->groupsRepo->HopReferences(QSet<int>(profileIds.cbegin(), profileIds.cend()), deletedGroup);
    if (refs.isEmpty()) return {};
    constexpr qsizetype shown = 5;
    QString text = QStringLiteral("\n\n") + QObject::tr("These groups use a profile being deleted as their front or landing proxy. It will be removed from them, so they will connect without it:");
    for (qsizetype i = 0; i < std::min(refs.size(), shown); ++i) {
        const auto &ref = refs[i];
        text += QLatin1Char('\n') + (ref.role == Configs::HopRole::Front ? QObject::tr("%1 (front proxy)") : QObject::tr("%1 (landing proxy)")).arg(ref.groupName);
    }
    if (refs.size() > shown) text += QLatin1Char('\n') + QCoreApplication::translate("Validation", "…and %n more", nullptr, static_cast<int>(refs.size() - shown));
    return text;
}
