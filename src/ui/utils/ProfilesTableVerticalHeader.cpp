#include "include/ui/utils/ProfilesTableVerticalHeader.h"
#include "include/ui/utils/ProfilesFilterProxyModel.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "include/ui/utils/ProfilesTableMotion.h"
#include "include/ui/setting/ThemeManager.hpp"
#include <QPainter>
#include <QTableView>
#include <QFontMetrics>
#include <QIcon>
#include <QPixmap>

#include <algorithm>

namespace {
    // The Throne theme's number column.
    constexpr int kNumberMargin = 8;
    constexpr int kLightWidth = 12;
    constexpr int kPinWidth = 19;
}

ProfilesTableVerticalHeader::ProfilesTableVerticalHeader(QWidget *parent)
    : QHeaderView(Qt::Vertical, parent) {
    setSectionsClickable(true);
}

void ProfilesTableVerticalHeader::setProfilesModel(ProfilesTableModel *model, ProfilesFilterProxyModel *proxy) {
    if (m_model == model && m_proxy == proxy) return;
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    if (m_proxy) disconnect(m_proxy, nullptr, this, nullptr);
    m_model = model;
    m_proxy = proxy;
    if (m_model) {
        connect(m_model, &ProfilesTableModel::dataChanged, this, [this](const QModelIndex &topLeft, const QModelIndex &bottomRight) {
            for (int r = topLeft.row(); r <= bottomRight.row(); ++r) {
                const int section = m_proxy ? m_proxy->toProxyRow(r) : r;
                if (section >= 0) updateSection(section);
            }
        });
        connect(m_model, &ProfilesTableModel::modelReset, this, [this]() {
            updateWidthFromRowCount();
            update();
        });
    }
    if (m_proxy) {
        connect(m_proxy, &QAbstractItemModel::rowsInserted, this, [this] { update(); });
        connect(m_proxy, &QAbstractItemModel::rowsRemoved, this, [this] { update(); });
    }
    updateWidthFromRowCount();
    update();
}

void ProfilesTableVerticalHeader::updateWidthFromRowCount() {
    const QFontMetrics fm(font());
    int rows = m_model ? m_model->rowCount() : 0;
    if (themeManager()->look() != nullptr) {
        const int digits = std::max(2, static_cast<int>(QString::number(rows).size()));
        setFixedWidth(1 + kNumberMargin + std::max(fm.horizontalAdvance(QLatin1Char('0')) * digits, kLightWidth) + 6 + (m_pinnedVisible ? kPinWidth : 0));
        return;
    }
    QString maxNum = (rows <= 0) ? QStringLiteral("1  ") : (QString::number(rows) + QStringLiteral("  "));
    int wNum = fm.horizontalAdvance(maxNum);
    int wCheck = fm.horizontalAdvance(QStringLiteral("✓"));
    int w = qMax(wNum, wCheck) + 8;
    if (m_pinnedVisible) w += fontMetrics().height() + 6;
    setMinimumWidth(w);
    setMaximumWidth(w);
}

bool ProfilesTableVerticalHeader::setPinnedVisible(bool visible) {
    if (m_pinnedVisible == visible) return false;
    m_pinnedVisible = visible;
    updateWidthFromRowCount();
    updateGeometry();
    update();
    return true;
}

void ProfilesTableVerticalHeader::paintSection(QPainter *painter, const QRect &rect, int logicalIndex) const {
    if (const auto *look = themeManager()->look()) {
        paintLookSection(painter, rect, logicalIndex, *look);
        return;
    }
    if (m_motion != nullptr && m_motion->paintsHeader()) {
        paintMovingSection(painter, rect, logicalIndex);
        return;
    }
    const int sourceRow = m_proxy ? m_proxy->toSourceRow(logicalIndex) : logicalIndex;
    const ThemeTokens &tokens = themeManager()->tokens;
    const bool marked = tokens.runningMark.isValid() && m_model && m_model->isStartedRow(sourceRow);
    painter->save();
    painter->fillRect(rect, marked ? tokens.runningMark : palette().color(QPalette::Button));
    const int pinWidth = m_pinnedVisible ? fontMetrics().height() + 6 : 0;
    if (m_pinnedVisible && m_model && m_model->isPinnedRow(sourceRow)) {
        const int side = fontMetrics().height();
        const QRect iconRect(rect.left() + 3, rect.center().y() - side / 2, side, side);
        paintPin(painter, iconRect, marked ? tokens.onRunningMark : tokens.accent);
    }
    if (rect.width() > 1) {
        painter->setPen(palette().color(QPalette::Mid));
        painter->drawLine(rect.topRight(), rect.bottomRight());
    }
    QString text;
    if (m_model) {
        text = m_model->rowLabel(sourceRow, logicalIndex);
    } else {
        text = QString::number(logicalIndex + 1) + QStringLiteral("  ");
    }
    painter->setPen(marked ? tokens.onRunningMark : palette().color(foregroundRole()));
    painter->drawText(rect.adjusted(pinWidth, 0, 0, 0), Qt::AlignCenter, text);
    const QAbstractItemModel *rows = m_proxy ? static_cast<QAbstractItemModel *>(m_proxy) : m_model;
    if (rows != nullptr && ProfilesTableModel::endsPinnedBlock(rows->index(logicalIndex, 0))) {
        painter->fillRect(QRect(rect.left(), rect.bottom() - 1, rect.width(), 2), tokens.muted);
    }
    painter->restore();
}

// The glyph is drawn dark; recolored like the row number so it shows on every theme.
void ProfilesTableVerticalHeader::paintPin(QPainter *painter, const QRect &box, const QColor &color) const {
    QPixmap pin = QIcon(QStringLiteral(":/icon/material/keep.png")).pixmap(box.size(), devicePixelRatioF());
    QPainter tint(&pin);
    tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
    tint.fillRect(pin.rect(), color);
    tint.end();
    painter->drawPixmap(box, pin);
}

// The row begins here, and the running one's number gives way to a light.
void ProfilesTableVerticalHeader::paintLookSection(QPainter *painter, const QRect &section, int logicalIndex, const ThroneLook &look) const {
    const bool mirrored = isRightToLeft();
    const QRect rect = section.adjusted(0, 0, 0, -ThronePaint::kLineRoom);
    painter->save();
    painter->setClipRect(section, Qt::IntersectClip);
    if (m_motion != nullptr) m_motion->paintRow(painter, logicalIndex, true);
    if (m_pinnedVisible && m_model && m_model->isPinnedRow(m_proxy ? m_proxy->toSourceRow(logicalIndex) : logicalIndex)) {
        constexpr int side = 15;
        paintPin(painter, QRect(mirrored ? rect.right() - 5 - side : rect.left() + 6, rect.center().y() - side / 2 + 1, side, side), look.ink3);
    }
    if (const qreal shown = m_motion != nullptr ? m_motion->numberOpacity(logicalIndex) : 1; shown > 0) {
        painter->setPen(ProfilesTableMotion::withAlpha(look.muted, shown));
        painter->drawText(rect.adjusted(kNumberMargin, 0, -kNumberMargin, 0), Qt::AlignRight | Qt::AlignVCenter, QString::number(logicalIndex + 1));
    }
    if (m_motion != nullptr) {
        constexpr qreal reach = kNumberMargin + kLightWidth / 2.0;
        m_motion->paintLight(painter, mirrored ? rect.left() + reach : rect.left() + rect.width() - reach);
    }
    painter->restore();
}

// paintSection plus the motion layers: the fading ✓ and the connecting spinner.
void ProfilesTableVerticalHeader::paintMovingSection(QPainter *painter, const QRect &rect, int logicalIndex) const {
    const int sourceRow = m_proxy ? m_proxy->toSourceRow(logicalIndex) : logicalIndex;
    const ThemeTokens &tokens = themeManager()->tokens;
    const int id = m_model ? m_model->profileIdAt(sourceRow) : -1;
    const qreal look = id >= 0 ? m_motion->runningLook(id, m_model->isStartedRow(sourceRow)) : 0;
    // A stylesheet theme fills the running row's cell; the fill fades with the look.
    const qreal mark = tokens.runningMark.isValid() ? look : 0;
    const QColor ink = ProfilesTableMotion::mixed(palette().color(foregroundRole()), tokens.onRunningMark, mark);
    painter->save();
    painter->fillRect(rect, ProfilesTableMotion::mixed(palette().color(QPalette::Button), tokens.runningMark, mark));
    const int pinWidth = m_pinnedVisible ? fontMetrics().height() + 6 : 0;
    if (m_pinnedVisible && m_model && m_model->isPinnedRow(sourceRow)) {
        const int side = fontMetrics().height();
        const QRect iconRect(rect.left() + 3, rect.center().y() - side / 2, side, side);
        paintPin(painter, iconRect, mark > 0.5 ? tokens.onRunningMark : tokens.accent);
    }
    if (rect.width() > 1) {
        painter->setPen(palette().color(QPalette::Mid));
        painter->drawLine(rect.topRight(), rect.bottomRight());
    }
    const QRect textRect = rect.adjusted(pinWidth, 0, 0, 0);
    const QString number = QString::number(logicalIndex + 1) + QStringLiteral("  ");
    if (m_motion->isConnecting(id)) {
        ProfilesTableMotion::paintSpinner(painter, QPointF(textRect.center().x() + 0.5, rect.center().y() + 0.5), m_motion->spinnerAngle(),
                                          ProfilesTableMotion::kConnectingColor);
    } else {
        if (look < 1) {
            painter->setPen(ProfilesTableMotion::withAlpha(ink, ink.alphaF() * (1 - look)));
            painter->drawText(textRect, Qt::AlignCenter, number);
        }
        if (look > 0) {
            painter->setPen(ProfilesTableMotion::withAlpha(ink, ink.alphaF() * look));
            painter->drawText(textRect, Qt::AlignCenter, QStringLiteral("✓"));
        }
    }
    const QAbstractItemModel *rows = m_proxy ? static_cast<QAbstractItemModel *>(m_proxy) : m_model;
    if (rows != nullptr && ProfilesTableModel::endsPinnedBlock(rows->index(logicalIndex, 0))) {
        painter->fillRect(QRect(rect.left(), rect.bottom() - 1, rect.width(), 2), tokens.muted);
    }
    painter->restore();
}
