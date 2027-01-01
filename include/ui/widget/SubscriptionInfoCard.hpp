#pragma once

#include <QFrame>
#include <QUrl>
#include <memory>

namespace Configs {
    class Group;
}

class QLabel;
class QProgressBar;
class QPushButton;
class QResizeEvent;
class QEvent;

class SubscriptionInfoCard : public QFrame {
    Q_OBJECT
public:
    explicit SubscriptionInfoCard(QWidget *parent = nullptr);
    ~SubscriptionInfoCard() override = default;

    void setGroup(const std::shared_ptr<Configs::Group> &group);
    void applyTheme();
    [[nodiscard]] bool hasSubscription() const;

    static QString expiryText(qint64 expire);

signals:
    void cardVisibilityChanged();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setupUi();
    void applyMetrics();
    void updateData();
    void updateLayout();
    void updateInfoButton();
    void showDetails();
    void setLinksCompact(bool compact);
    [[nodiscard]] int requiredWidth() const;
    void reportGeometry();

    std::shared_ptr<Configs::Group> m_group;
    QString m_announceHash;
    QUrl m_webUrl;
    QUrl m_supportUrl;
    bool m_hasInterval = false;
    bool m_announceUnseen = false;
    int m_chipHeight = 0;
    int m_iconSize = 0;
    int m_reportedHeight = 0;

    QLabel *m_titleLabel = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QLabel *m_quotaLabel = nullptr;

    QFrame *m_expiryBadge = nullptr;
    QLabel *m_expiryIcon = nullptr;
    QLabel *m_expiryLabel = nullptr;

    QFrame *m_intervalBadge = nullptr;
    QLabel *m_intervalIcon = nullptr;
    QLabel *m_intervalLabel = nullptr;

    QFrame *m_sepQuota = nullptr;
    QFrame *m_sepExpiry = nullptr;
    QFrame *m_sepInterval = nullptr;
    QFrame *m_sepActions = nullptr;

    QPushButton *m_btnInfo = nullptr;
    QPushButton *m_btnPortal = nullptr;
    QPushButton *m_btnSupport = nullptr;
    QPushButton *m_btnClose = nullptr;
};
