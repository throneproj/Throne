#pragma once

#include <QString>

class QAbstractButton;
class QAction;
class QMenu;
class QMenuBar;
class QPoint;
class QPushButton;
class QToolButton;
class QWidget;

namespace Accessibility {
    void SetWidgetInfo(QWidget *widget, const QString &name, const QString &description = {});

    void FocusFirstEnabledAction(QMenu *menu);

    // Builds an independent QMenu that mirrors `source` actions/submenus on open without sharing QMenu ownership across parents.
    QMenu *CreateMirroredMenu(QMenu *source, QWidget *parent = nullptr);
    void SyncMirroredMenu(QMenu *source, QMenu *mirror);

    // Ensures non-native in-window menu bar behavior and reliable keyboard/Orca navigation into opened submenus.
    void MakeMenuBarAccessible(QMenuBar *menuBar);

    // Opens a popup menu synchronously with keyboard focus and the first enabled item selected.
    QAction *ExecAccessibleMenu(QMenu *menu, const QPoint &globalPos);

    // Makes a QToolButton or QPushButton with an attached menu operable via keyboard (Enter, Space, Down, Alt+Down) and AT-SPI press actions.
    void MakeMenuButtonAccessible(QToolButton *button, const QString &name = {}, const QString &description = {});
    void MakeMenuButtonAccessible(QPushButton *button, const QString &name = {}, const QString &description = {});

    // Notifies screen readers when a non-focused item view changes its active row (e.g. CommandPalette).
    void AnnounceCurrentRow(QWidget *view, int row);
} // namespace Accessibility
