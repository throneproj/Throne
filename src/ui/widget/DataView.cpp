#include "include/ui/widget/DataView.hpp"

#include "include/ui/setting/ThemeManager.hpp"
#include "include/ui/utils/MotionPrefs.h"
#include "include/ui/utils/ProfilesTableMotion.h"

#include <QFocusEvent>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionFocusRect>
#include <QTextDocument>
#include <QToolTip>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
    using Tone = DataViewContent::Tone;

    constexpr int kFrameMs = 40;
    constexpr int kFadeMs = 220;
    constexpr int kFadeInMs = 160;
    constexpr int kTweenMs = 220;
    constexpr int kDrift = 3;
    constexpr int kMaxLeaving = 2;
    constexpr int kMargin = 4;
    constexpr int kBarHeight = 6;
    constexpr int kBarMaxWidth = 360;
    constexpr qreal kBarShare = 0.55;
    constexpr int kCaptionGap = 8;
    constexpr int kLinkPad = 3;
    constexpr QChar kEllipsis = u'…';
    constexpr QLatin1String kCaptionReserve("100%");

    qreal outCubic(qreal t) {
        const qreal u = 1 - t;
        return 1 - u * u * u;
    }

    QString rowText(const DataViewContent::Row &row) {
        if (row.bar) return row.bar->caption;
        QString text;
        for (const auto &span : row.spans) text += span.text;
        return text;
    }

    QString plainText(const DataViewContent &content) {
        QString text;
        for (qsizetype i = 0; i < content.rows.size(); ++i) {
            if (i > 0) text += QLatin1Char('\n');
            text += rowText(content.rows.at(i));
        }
        return text;
    }

    // Bar values are left out: they tween.
    bool sameLook(const DataViewContent::Row &a, const DataViewContent::Row &b) {
        if (a.bar.has_value() != b.bar.has_value()) return false;
        if (!a.bar) return a.spans == b.spans;
        if (a.bar->caption != b.bar->caption || a.bar->segments.size() != b.bar->segments.size()) return false;
        for (qsizetype i = 0; i < a.bar->segments.size(); ++i) {
            if (a.bar->segments.at(i).tone != b.bar->segments.at(i).tone) return false;
        }
        return true;
    }

    int letterCount(const QString &text) {
        return int(std::count_if(text.cbegin(), text.cend(), [](QChar c) { return c.isLetterOrNumber(); }));
    }

    QList<qreal> sharesOf(const DataViewContent::Bar &bar) {
        QList<qreal> shares;
        shares.reserve(bar.segments.size());
        for (const auto &segment : bar.segments) {
            shares.append(bar.total > 0 ? std::clamp<qreal>(qreal(segment.value) / qreal(bar.total), 0, 1) : 0);
        }
        return shares;
    }

    // About three characters and the ellipsis; the extra pixel because elidedText drops a character ending exactly at the limit.
    qreal elisionFloor(const QFontMetricsF &metrics, const QString &text, qreal width) {
        qsizetype keep = std::min<qsizetype>(3, text.size());
        if (keep < text.size() && text.at(keep - 1).isHighSurrogate()) ++keep;
        if (keep >= text.size()) return width;
        return std::min(width, metrics.horizontalAdvance(text, int(keep)) + metrics.horizontalAdvance(kEllipsis) + 1);
    }

    // Shortens texts until widths sum to at most available; true when anything was cut. A dropped span keeps its place, empty.
    bool fitRow(const QList<DataViewContent::Span> &spans, const QFontMetricsF &metrics, qreal available, QList<QString> &texts,
                QList<qreal> &widths) {
        const qsizetype count = spans.size();
        texts.resize(count);
        widths.resize(count);
        qreal total = 0;
        for (qsizetype i = 0; i < count; ++i) {
            texts[i] = spans.at(i).text;
            widths[i] = metrics.horizontalAdvance(texts.at(i));
            total += widths.at(i);
        }
        if (total <= available) return false;

        // Elidable spans give way first, the widest first, none below its floor.
        QList<qreal> floors(count, 0);
        qreal slack = 0;
        qreal widest = 0;
        for (qsizetype i = 0; i < count; ++i) {
            if (!spans.at(i).elidable) continue;
            floors[i] = elisionFloor(metrics, texts.at(i), widths.at(i));
            slack += widths.at(i) - floors.at(i);
            widest = std::max(widest, widths.at(i));
        }
        if (slack > 0) {
            const qreal excess = total - available;
            const auto freedAt = [&](qreal cap) {
                qreal freed = 0;
                for (qsizetype i = 0; i < count; ++i) {
                    if (spans.at(i).elidable) freed += widths.at(i) - std::clamp(cap, floors.at(i), widths.at(i));
                }
                return freed;
            };
            qreal cap = 0;
            if (slack > excess) {
                qreal low = 0;
                qreal high = widest;
                for (int step = 0; step < 20; ++step) {
                    const qreal middle = (low + high) / 2;
                    if (freedAt(middle) >= excess) low = middle;
                    else high = middle;
                }
                cap = low;
            }
            total = 0;
            for (qsizetype i = 0; i < count; ++i) {
                if (spans.at(i).elidable) {
                    const qreal allotted = std::clamp(cap, floors.at(i), widths.at(i));
                    if (allotted < widths.at(i)) {
                        texts[i] = metrics.elidedText(texts.at(i), Qt::ElideRight, allotted);
                        widths[i] = metrics.horizontalAdvance(texts.at(i));
                    }
                }
                total += widths.at(i);
            }
            if (total <= available) return true;
        }

        // Still too wide: the row is cut at its end, before any pinned spans. A stub of the cut span, or a bare separator, gives way
        // to the ellipsis.
        const qreal ellipsisWidth = metrics.horizontalAdvance(kEllipsis);
        if (available < ellipsisWidth) {
            texts.clear();
            widths.clear();
            return true;
        }
        qsizetype end = count;
        qreal room = available;
        while (end > 0 && spans.at(end - 1).pinned) room -= widths.at(--end);
        if (end == 0 || room < ellipsisWidth) {
            end = count;
            room = available;
        }
        qsizetype kept = 0;
        qreal used = 0;
        while (kept < end && used + widths.at(kept) <= room - ellipsisWidth) used += widths.at(kept++);
        if (kept == end) return true;
        // A limit under the span's own width makes elidedText cut it even where the span alone would fit.
        QString cut = metrics.elidedText(texts.at(kept), Qt::ElideRight, std::min(room - used, widths.at(kept) - 1));
        if (kept == 0 || letterCount(cut) >= 3) {
            if (cut.isEmpty()) cut = kEllipsis;
            widths[kept] = metrics.horizontalAdvance(cut);
            texts[kept] = std::move(cut);
            ++kept;
        }
        while (kept > 1 && letterCount(texts.at(kept - 1)) == 0) --kept;
        QString &last = texts[kept - 1];
        if (!last.endsWith(kEllipsis) && !last.endsWith(QLatin1String("..."))) {
            last += kEllipsis;
            widths[kept - 1] = metrics.horizontalAdvance(last);
        }
        for (qsizetype i = kept; i < end; ++i) {
            texts[i].clear();
            widths[i] = 0;
        }
        return true;
    }

    void fillTrack(QPainter &painter, const QRectF &track, qreal from, qreal to, const QColor &color) {
        const qreal radius = track.height() / 2;
        const qreal capLeft = track.left() + radius;
        const qreal capRight = track.right() - radius;
        painter.setBrush(color);
        const qreal middleFrom = std::max(from, capLeft);
        const qreal middleTo = std::min(to, capRight);
        if (middleTo > middleFrom) painter.drawRect(QRectF(middleFrom, track.top(), middleTo - middleFrom, track.height()));
        // Each round end is its circle clipped to the covered part; clip rects snap to device pixels, where the edges already sit.
        if (from < capLeft) {
            painter.setClipRect(QRectF(from, track.top(), std::min(to, capLeft) - from, track.height()));
            painter.drawEllipse(QRectF(track.left(), track.top(), 2 * radius, 2 * radius));
            painter.setClipping(false);
        }
        if (to > capRight) {
            const qreal start = std::max(from, capRight);
            painter.setClipRect(QRectF(start, track.top(), to - start, track.height()));
            painter.drawEllipse(QRectF(track.right() - 2 * radius, track.top(), 2 * radius, 2 * radius));
            painter.setClipping(false);
        }
    }
}

qreal DataView::Tween::at(qsizetype index, qint64 t) const {
    const qreal target = to.at(index);
    if (duration <= 0 || t >= start + duration) return target;
    const qreal origin = from.at(index);
    if (t <= start) return origin;
    return origin + (target - origin) * outCubic(qreal(t - start) / duration);
}

QList<qreal> DataView::Tween::shownAt(qint64 t) const {
    QList<qreal> shown;
    shown.reserve(to.size());
    for (qsizetype i = 0; i < to.size(); ++i) shown.append(at(i, t));
    return shown;
}

qreal DataView::Fade::progress(qint64 t) const {
    if (duration <= 0 || t >= start + duration) return 1;
    if (t <= start) return 0;
    return outCubic(qreal(t - start) / duration);
}

qreal DataView::Fade::opacity(qint64 t) const {
    return fromOpacity + (toOpacity - fromOpacity) * progress(t);
}

int DataView::Fade::dy(qint64 t) const {
    return qRound(fromDy + (toDy - fromDy) * progress(t));
}

DataView::DataView(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    m_clock.start();
    m_timer.setTimerType(Qt::CoarseTimer);
    m_timer.setInterval(kFrameMs);
    connect(&m_timer, &QTimer::timeout, this, &DataView::tick);
    connect(themeManager(), &ThemeManager::themeChanged, this, [this] { update(); });
}

QSize DataView::sizeHint() const {
    return {256, 2 * fontMetrics().lineSpacing() + 2 * kMargin};
}

QSize DataView::minimumSizeHint() const {
    return {0, 0};
}

// ---- content

void DataView::setContent(const DataViewContent &content) {
    if (content == m_current.content) return;
    const QString focusAction = focusedAction();
    const bool animate = canRun() && MotionPrefs::enabled();
    if (!animate) settle();
    const qint64 t = now();
    if (!content.isEmpty() && !m_current.content.isEmpty() && content.key == m_current.content.key) {
        updateInPlace(content, animate, t);
    } else {
        replace(content, animate, t);
    }
    linksChanged(focusAction);
    const QString description = plainText(content);
    if (description != accessibleDescription()) setAccessibleDescription(description);
    ensureTimer();
}

void DataView::updateInPlace(const DataViewContent &content, bool animate, qint64 t) {
    Layer &layer = m_current;
    Layout layout = layOut(content);
    std::array<Tween, kMaxRows> bars;
    const bool sameRows = layout.rowCount == layer.layout.rowCount;
    for (int r = 0; r < layout.rowCount; ++r) {
        const DataViewContent::Row &row = content.rows.at(r);
        const DataViewContent::Row *before = r < layer.layout.rowCount ? &layer.content.rows.at(r) : nullptr;
        if (row.bar) {
            const bool hadBar = before != nullptr && before->bar.has_value();
            bars[r] = tweenTo(hadBar ? layer.bars[r].shownAt(t) : QList<qreal>(), sharesOf(*row.bar), animate, t);
            if (!animate && hadBar && bars[r].to != layer.bars[r].to) update(layout.rows[r].barRect.adjusted(-1, -1, 1, 1));
        }
        if (sameRows && !sameLook(*before, row)) update(layout.rows[r].rect);
    }
    if (!sameRows) update();
    if (layer.sharedBar && !(layout.rowCount > 0 && content.rows.at(0).bar)) layer.sharedBar = false;
    layer.content = content;
    layer.layout = std::move(layout);
    layer.bars = std::move(bars);
}

void DataView::replace(const DataViewContent &content, bool animate, qint64 t) {
    if (content.isEmpty() && m_current.content.isEmpty()) {
        m_current.content = content;
        return;
    }
    Layer next;
    next.content = content;
    next.layout = layOut(content);
    const bool fromEmpty = m_current.content.isEmpty();
    const auto firstBar = [](const Layer &layer) {
        return layer.layout.rowCount > 0 && layer.content.rows.at(0).bar ? &*layer.content.rows.at(0).bar : nullptr;
    };
    const DataViewContent::Bar *oldBar = firstBar(m_current);
    const DataViewContent::Bar *newBar = firstBar(next);
    const bool carried = animate && oldBar != nullptr && newBar != nullptr && oldBar->segments.size() == newBar->segments.size();
    for (int r = 0; r < next.layout.rowCount; ++r) {
        const DataViewContent::Row &row = content.rows.at(r);
        if (row.bar) next.bars[r] = tweenTo(r == 0 && carried ? m_current.bars[0].shownAt(t) : QList<qreal>(), sharesOf(*row.bar), animate, t);
    }
    if (animate) {
        if (!fromEmpty) {
            Layer &leaving = m_current;
            if (carried) {
                next.sharedBar = true;
                next.barShift = leaving.layout.rows[0].barRect.topLeft() + barOffset(leaving, t) - next.layout.rows[0].barRect.topLeft();
            }
            leaving.fade = Fade{t, kFadeMs, leaving.fade.opacity(t), 0, leaving.fade.dy(t), -kDrift};
            leaving.sharedBar = false;
            leaving.barHandedOn = carried;
            m_leaving.append(std::move(m_current));
            if (m_leaving.size() > kMaxLeaving) m_leaving.removeFirst();
        }
        if (!content.isEmpty()) next.fade = Fade{t, fromEmpty ? kFadeInMs : kFadeMs, 0, 1, kDrift, 0};
    }
    m_current = std::move(next);
    update();
}

DataView::Tween DataView::tweenTo(const QList<qreal> &shown, QList<qreal> target, bool animate, qint64 t) {
    Tween tween;
    tween.to = std::move(target);
    if (!animate) return tween;
    tween.from.resize(tween.to.size());
    for (qsizetype i = 0; i < tween.to.size(); ++i) tween.from[i] = i < shown.size() ? shown.at(i) : 0;
    if (tween.from != tween.to) {
        tween.start = t;
        tween.duration = kTweenMs;
    }
    return tween;
}

QPoint DataView::barOffset(const Layer &layer, qint64 t) {
    if (!layer.sharedBar) return {0, layer.fade.dy(t)};
    const qreal rest = 1 - layer.fade.progress(t);
    return {qRound(layer.barShift.x() * rest), qRound(layer.barShift.y() * rest)};
}

// ---- clock

bool DataView::canRun() const {
    return isVisible() && !window()->isMinimized();
}

bool DataView::moving(qint64 t) const {
    if (!m_leaving.isEmpty() || m_current.fade.runningAt(t)) return true;
    return std::any_of(m_current.bars.cbegin(), m_current.bars.cend(), [t](const Tween &tween) { return tween.runningAt(t); });
}

void DataView::ensureTimer() {
    if (m_timer.isActive() || !moving(now())) return;
    m_lastTick = now();
    m_timer.start();
}

void DataView::tick() {
    if (!canRun()) {
        settle();
        return;
    }
    const qint64 t = now();
    const qint64 since = m_lastTick;
    m_lastTick = t;
    bool fading = m_current.fade.changedBetween(since, t);
    for (const Layer &layer : std::as_const(m_leaving)) fading = fading || layer.fade.changedBetween(since, t);
    if (fading) {
        update();
    } else {
        for (int r = 0; r < m_current.layout.rowCount; ++r) {
            const RowBox &row = m_current.layout.rows[r];
            if (row.bar && m_current.bars[r].changedBetween(since, t)) update(row.barRect.adjusted(-1, -1, 1, 1));
        }
    }
    m_leaving.removeIf([t](const Layer &layer) { return !layer.fade.runningAt(t); });
    if (!moving(t)) m_timer.stop();
}

void DataView::settle() {
    const bool wasMoving = m_timer.isActive() || !m_leaving.isEmpty();
    m_timer.stop();
    m_leaving.clear();
    m_current.fade = {};
    m_current.sharedBar = false;
    for (Tween &tween : m_current.bars) tween.duration = 0;
    if (wasMoving) update();
}

// ---- layout

DataView::Layout DataView::layOut(const DataViewContent &content) const {
    Layout layout;
    layout.rowCount = int(std::min<qsizetype>(content.rows.size(), kMaxRows));
    if (layout.rowCount == 0) return layout;
    const QFontMetrics lineMetrics = fontMetrics();
    const QFontMetricsF metrics(font());
    const int lineHeight = lineMetrics.lineSpacing();
    const int available = std::max(0, width() - 2 * kMargin);
    const bool rtl = isRightToLeft();
    const int top = (height() - layout.rowCount * lineHeight) / 2;
    const int ascent = (lineHeight - lineMetrics.height()) / 2 + lineMetrics.ascent();
    // QPainter's underline offset (rounded up, inside the descent), kept inside the row: a hover repaints only that.
    const int below = lineHeight - 1 - ascent;
    layout.underline = std::clamp(qFloor(std::min<qreal>(qCeil(metrics.underlinePos()) + 0.5, metrics.descent() - 0.5)), 1, std::max(1, below));
    layout.hoverUnderline = std::max(0, std::min(layout.underline, below - 1));
    QList<QString> texts;
    QList<qreal> widths;
    for (int r = 0; r < layout.rowCount; ++r) {
        const DataViewContent::Row &row = content.rows.at(r);
        RowBox &box = layout.rows[r];
        box.rect = QRect(0, top + r * lineHeight, width(), lineHeight);
        const int baseline = box.rect.top() + ascent;
        box.firstSpan = int(layout.spans.size());

        if (row.bar) {
            box.bar = true;
            int barWidth = qRound(std::min<qreal>(kBarMaxWidth, kBarShare * available));
            if (barWidth < kBarHeight) barWidth = 0;
            QString caption = row.bar->caption;
            qreal captionWidth = metrics.horizontalAdvance(caption);
            const int gap = barWidth > 0 && !caption.isEmpty() ? kCaptionGap : 0;
            const qreal room = available - barWidth - gap;
            if (captionWidth > room) {
                caption = room > 0 ? metrics.elidedText(caption, Qt::ElideRight, room) : QString();
                captionWidth = metrics.horizontalAdvance(caption);
                box.cut = true;
            }
            const int shownGap = caption.isEmpty() ? 0 : gap;
            // Centred with room for the widest caption, so the bar stays put while its percentage gains digits.
            const qreal captionRoom = caption.isEmpty() ? 0 : std::max(captionWidth, std::min(metrics.horizontalAdvance(kCaptionReserve), room));
            const int groupWidth = barWidth + shownGap + qCeil(captionRoom);
            const int left = kMargin + std::max(0, (available - groupWidth) / 2);
            const qreal capHeight = metrics.capHeight();
            const int barTop = capHeight > 0 ? qRound(baseline - capHeight / 2 - kBarHeight / 2.0)
                                             : box.rect.top() + (lineHeight - kBarHeight) / 2;
            box.barRect = QRect(rtl ? left + groupWidth - barWidth : left, barTop, barWidth, kBarHeight);
            box.groupRect = QRect(left, box.rect.top(), groupWidth, lineHeight);
            box.captionPos = QPointF(rtl ? box.barRect.left() - shownGap - captionWidth : left + barWidth + shownGap, baseline);
            box.caption = std::move(caption);
            continue;
        }

        box.cut = fitRow(row.spans, metrics, available, texts, widths);
        qreal rowWidth = 0;
        for (const qreal advance : std::as_const(widths)) rowWidth += advance;
        const qreal left = std::round(kMargin + std::max<qreal>(0, (available - rowWidth) / 2));
        qreal x = rtl ? left + rowWidth : left;
        for (qsizetype i = 0; i < texts.size(); ++i) {
            const DataViewContent::Span &source = row.spans.at(i);
            SpanBox span;
            if (rtl) x -= widths.at(i);
            span.rect = QRectF(x, box.rect.top(), widths.at(i), lineHeight);
            if (!rtl) x += widths.at(i);
            span.text = texts.at(i);
            span.baseline = baseline;
            span.tone = source.tone;
            if (!source.action.isEmpty() && !span.text.isEmpty()) {
                span.link = int(layout.links.size());
                layout.links.append(LinkBox{span.rect.adjusted(-kLinkPad, 0, kLinkPad, 0).toAlignedRect(), source.action});
            }
            layout.spans.append(std::move(span));
        }
        box.spanCount = int(layout.spans.size()) - box.firstSpan;
    }
    return layout;
}

void DataView::relayout() {
    const QString focusAction = focusedAction();
    m_current.layout = layOut(m_current.content);
    for (Layer &layer : m_leaving) layer.layout = layOut(layer.content);
    linksChanged(focusAction);
    update();
}

void DataView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    relayout();
}

void DataView::changeEvent(QEvent *event) {
    switch (event->type()) {
    case QEvent::FontChange:
    case QEvent::StyleChange:
    case QEvent::PaletteChange:
    case QEvent::LayoutDirectionChange:
        relayout();
        break;
    default:
        break;
    }
    QWidget::changeEvent(event);
}

void DataView::hideEvent(QHideEvent *event) {
    settle();
    m_mouseInside = false;
    refreshHover();
    QWidget::hideEvent(event);
}

// ---- painting

QColor DataView::toneColor(Tone tone) const {
    const QColor text = palette().color(QPalette::WindowText);
    const ThemeTokens &tokens = themeManager()->tokens;
    QColor color;
    switch (tone) {
    case Tone::Text: return text;
    case Tone::Faded: return ProfilesTableMotion::withAlpha(text, text.alphaF() * 0.75);
    case Tone::Faint: return ProfilesTableMotion::withAlpha(text, text.alphaF() * 0.35);
    case Tone::Info: color = tokens.info; break;
    case Tone::Success: color = tokens.success; break;
    case Tone::Warning: color = tokens.warning; break;
    case Tone::Danger: color = tokens.danger; break;
    case Tone::Muted: color = tokens.muted; break;
    case Tone::Accent: color = tokens.accent; break;
    case Tone::LatencyGood: color = tokens.rowText.success; break;
    case Tone::LatencyFair: color = tokens.rowText.warning; break;
    case Tone::LatencySlow: color = tokens.rowText.danger; break;
    case Tone::LatencyFailed: color = tokens.rowText.muted; break;
    }
    return color.isValid() ? color : text;
}

void DataView::paintEvent(QPaintEvent *event) {
    if (m_current.content.isEmpty() && m_leaving.isEmpty()) return;
    QPainter painter(this);
    const qint64 t = frameTime();
    const QRect dirty = event->rect();
    for (const Layer &layer : std::as_const(m_leaving)) paintLayer(painter, layer, t, dirty, false);
    paintLayer(painter, m_current, t, dirty, true);
}

void DataView::paintLayer(QPainter &painter, const Layer &layer, qint64 t, const QRect &dirty, bool current) const {
    const Layout &layout = layer.layout;
    const qreal opacity = layer.fade.opacity(t);
    const int dy = layer.fade.dy(t);
    for (int r = 0; r < layout.rowCount; ++r) {
        const RowBox &row = layout.rows[r];
        if (row.bar) {
            if (r == 0 && layer.barHandedOn) continue;
            const bool shared = r == 0 && layer.sharedBar;
            const QPoint offset = shared ? barOffset(layer, t) : QPoint(0, dy);
            const qreal alpha = shared ? 1 : opacity;
            if (alpha > 0 && dirty.intersects(row.groupRect.translated(offset))) {
                painter.setOpacity(alpha);
                paintBar(painter, layer, r, t, offset);
            }
            continue;
        }
        if (opacity <= 0) continue;
        painter.setOpacity(opacity);
        for (int i = row.firstSpan; i < row.firstSpan + row.spanCount; ++i) {
            const SpanBox &span = layout.spans.at(i);
            const QRect area = (span.link >= 0 ? layout.links.at(span.link).rect : span.rect.toAlignedRect()).translated(0, dy);
            if (!dirty.intersects(area)) continue;
            const QColor color = toneColor(span.tone);
            painter.setPen(color);
            painter.drawText(QPointF(span.rect.left(), span.baseline + dy), span.text);
            if (span.link < 0) continue;
            const bool hovered = current && span.link == m_hoverLink;
            const int underline = hovered ? layout.hoverUnderline : layout.underline;
            painter.fillRect(QRectF(span.rect.left(), span.baseline + dy + underline, span.rect.width(), hovered ? 2 : 1), color);
            if (current && span.link == m_focusLink && hasFocus()) {
                QStyleOptionFocusRect option;
                option.initFrom(this);
                option.rect = area;
                option.backgroundColor = palette().color(QPalette::Window);
                // windows11 strokes the frame with whatever brush the painter holds.
                painter.save();
                painter.setBrush(Qt::NoBrush);
                style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &painter, this);
                painter.restore();
            }
        }
    }
}

void DataView::paintBar(QPainter &painter, const Layer &layer, int row, qint64 t, const QPoint &offset) const {
    const RowBox &box = layer.layout.rows[row];
    const QColor text = toneColor(Tone::Text);
    if (box.barRect.width() > 0) {
        // Edges sit on the window's device pixels, which the widget's origin can fall between at 125 % or 150 %: the round ends
        // then meet the middle without a seam, and segments meet each other without the track showing through.
        const qreal dpr = devicePixelRatioF();
        const QPointF origin = QPointF(mapTo(window(), QPoint())) * dpr;
        const QPointF phase(origin.x() - std::floor(origin.x()), origin.y() - std::floor(origin.y()));
        const auto snapX = [&](qreal x) { return (std::round(x * dpr + phase.x()) - phase.x()) / dpr; };
        const QRectF bar(box.barRect.translated(offset));
        const qreal thickness = 2 * std::max<qreal>(1, std::round(bar.height() * dpr / 2)) / dpr;
        const qreal top = (std::round((bar.center().y() - thickness / 2) * dpr + phase.y()) - phase.y()) / dpr;
        const qreal left = snapX(bar.left());
        const QRectF track(left, top, snapX(bar.right()) - left, thickness);
        const qreal radius = track.height() / 2;
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(ProfilesTableMotion::withAlpha(text, text.alphaF() * 0.14));
        painter.drawRoundedRect(track, radius, radius);
        const QList<DataViewContent::Segment> &segments = layer.content.rows.at(row).bar->segments;
        const Tween &tween = layer.bars[row];
        const bool rtl = isRightToLeft();
        qreal filled = 0;
        qreal edge = rtl ? track.right() : track.left();
        for (qsizetype i = 0; i < segments.size() && i < tween.to.size(); ++i) {
            const qreal share = std::min<qreal>(std::max<qreal>(tween.at(i, t), 0), 1 - filled);
            if (share <= 0) continue;
            filled += share;
            const qreal next = snapX(rtl ? track.right() - filled * track.width() : track.left() + filled * track.width());
            if (next == edge) continue;
            const QColor color = toneColor(segments.at(i).tone);
            if (rtl) fillTrack(painter, track, next, edge, color);
            else fillTrack(painter, track, edge, next, color);
            edge = next;
        }
        painter.setRenderHint(QPainter::Antialiasing, false);
    }
    if (!box.caption.isEmpty()) {
        painter.setPen(text);
        painter.drawText(box.captionPos + offset, box.caption);
    }
}

// ---- links, focus and tool tips

int DataView::linkAt(const QPoint &pos) const {
    const QList<LinkBox> &links = m_current.layout.links;
    for (qsizetype i = 0; i < links.size(); ++i) {
        if (links.at(i).rect.contains(pos)) return int(i);
    }
    return -1;
}

QString DataView::focusedAction() const {
    const QList<LinkBox> &links = m_current.layout.links;
    return m_focusLink >= 0 && m_focusLink < links.size() ? links.at(m_focusLink).action : QString();
}

void DataView::linksChanged(const QString &focusAction) {
    const QList<LinkBox> &links = m_current.layout.links;
    if (links.isEmpty()) {
        m_focusLink = -1;
        // NoFocus first, or focusNextChild() could land back here.
        setFocusPolicy(Qt::NoFocus);
        if (hasFocus()) {
            focusNextChild();
            if (hasFocus()) clearFocus();
        } else if (window()->focusWidget() == this) {
            // An inactive window would hand focus back here on activation.
            clearFocus();
        }
    } else {
        setFocusPolicy(Qt::TabFocus);
        int index = -1;
        for (qsizetype i = 0; i < links.size() && index < 0; ++i) {
            if (links.at(i).action == focusAction) index = int(i);
        }
        m_focusLink = index >= 0 ? index : std::clamp(m_focusLink, 0, int(links.size()) - 1);
    }
    syncFocusRect();
    refreshHover();
}

void DataView::refreshHover() {
    const int link = m_mouseInside ? linkAt(m_mousePos) : -1;
    const QRect rect = link >= 0 ? m_current.layout.links.at(link).rect : QRect();
    if (link == m_hoverLink && rect == m_hoverRect) return;
    if (!m_hoverRect.isNull()) update(m_hoverRect);
    if (!rect.isNull()) update(rect);
    if ((link >= 0) != (m_hoverLink >= 0)) {
        if (link >= 0) setCursor(Qt::PointingHandCursor);
        else unsetCursor();
    }
    m_hoverLink = link;
    m_hoverRect = rect;
}

void DataView::syncFocusRect() {
    const QList<LinkBox> &links = m_current.layout.links;
    const QRect rect = hasFocus() && m_focusLink >= 0 && m_focusLink < links.size() ? links.at(m_focusLink).rect : QRect();
    if (rect == m_focusRect) return;
    if (!m_focusRect.isNull()) update(m_focusRect);
    if (!rect.isNull()) update(rect);
    m_focusRect = rect;
}

void DataView::mouseMoveEvent(QMouseEvent *event) {
    m_mousePos = event->position().toPoint();
    m_mouseInside = rect().contains(m_mousePos);
    refreshHover();
}

void DataView::leaveEvent(QEvent *event) {
    m_mouseInside = false;
    refreshHover();
    QWidget::leaveEvent(event);
}

void DataView::mousePressEvent(QMouseEvent *event) {
    const int link = event->button() == Qt::LeftButton ? linkAt(event->position().toPoint()) : -1;
    if (link < 0) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_pressedLink = link;
    m_pressedAction = m_current.layout.links.at(link).action;
}

void DataView::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton || m_pressedLink < 0) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    const int pressed = std::exchange(m_pressedLink, -1);
    const QString action = std::exchange(m_pressedAction, QString());
    const int link = linkAt(event->position().toPoint());
    if (link == pressed && m_current.layout.links.at(link).action == action) emit actionTriggered(action);
}

void DataView::keyPressEvent(QKeyEvent *event) {
    const QList<LinkBox> &links = m_current.layout.links;
    if (m_focusLink < 0 || m_focusLink >= links.size()) {
        QWidget::keyPressEvent(event);
        return;
    }
    switch (event->key()) {
    case Qt::Key_Left:
    case Qt::Key_Right: {
        const bool forward = (event->key() == Qt::Key_Right) != isRightToLeft();
        m_focusLink = std::clamp(m_focusLink + (forward ? 1 : -1), 0, int(links.size()) - 1);
        syncFocusRect();
        break;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat()) {
            const QString action = links.at(m_focusLink).action;
            emit actionTriggered(action);
        }
        break;
    default:
        QWidget::keyPressEvent(event);
        break;
    }
}

void DataView::focusInEvent(QFocusEvent *event) {
    const int count = int(m_current.layout.links.size());
    if (count > 0) {
        if (event->reason() == Qt::BacktabFocusReason) m_focusLink = count - 1;
        else if (event->reason() == Qt::TabFocusReason || m_focusLink < 0 || m_focusLink >= count) m_focusLink = 0;
    }
    syncFocusRect();
}

void DataView::focusOutEvent(QFocusEvent *) {
    syncFocusRect();
}

bool DataView::focusNextPrevChild(bool next) {
    const int target = m_focusLink + (next ? 1 : -1);
    if (hasFocus() && m_focusLink >= 0 && target >= 0 && target < m_current.layout.links.size()) {
        m_focusLink = target;
        syncFocusRect();
        return true;
    }
    return QWidget::focusNextPrevChild(next);
}

QString DataView::toolTipAt(const QPoint &pos, QRect *area) const {
    const Layout &layout = m_current.layout;
    const QList<DataViewContent::Row> &rows = m_current.content.rows;
    for (int r = 0; r < layout.rowCount; ++r) {
        const RowBox &row = layout.rows[r];
        if (row.bar && row.groupRect.contains(pos) && !rows.at(r).bar->toolTip.isEmpty()) {
            *area = row.groupRect;
            return rows.at(r).bar->toolTip;
        }
    }
    QString tip = m_current.content.toolTip;
    const bool rich = Qt::mightBeRichText(tip);
    for (int r = 0; r < layout.rowCount; ++r) {
        if (!layout.rows[r].cut) continue;
        const QString line = rowText(rows.at(r));
        if (tip.isEmpty()) tip = line;
        else if (rich) tip += QStringLiteral("<br>") + line.toHtmlEscaped();
        else tip += QLatin1Char('\n') + line;
    }
    *area = rect();
    return tip;
}

bool DataView::event(QEvent *event) {
    if (event->type() != QEvent::ToolTip) return QWidget::event(event);
    const auto *help = static_cast<QHelpEvent *>(event);
    QRect area;
    const QString tip = toolTipAt(help->pos(), &area);
    if (tip.isEmpty()) {
        QToolTip::hideText();
        event->ignore();
    } else {
        QToolTip::showText(help->globalPos(), tip, this, area);
    }
    return true;
}
