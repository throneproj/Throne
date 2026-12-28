#pragma once

#include <QList>
#include <QString>

#include <optional>

// What the data view shows: at most two rows. DataViewGenerator builds it on any thread; DataView paints it.
struct DataViewContent {
    // Resolved against the theme when painted, so a theme switch needs no rebuild.
    enum class Tone {
        Text,
        Faded,   // text at 75 %, for detail lines
        Faint,   // text at 35 %, for bar segments of skipped profiles
        Info,
        Success,
        Warning,
        Danger,
        Muted,
        Accent,
        // The profile table's latency colours (ThemeTokens::rowText), so a band reads the same in both places.
        LatencyGood,
        LatencyFair,
        LatencySlow,
        LatencyFailed,
    };

    struct Span {
        QString text;
        Tone tone = Tone::Text;
        // Set: the span is a link, and clicking it emits DataView::actionTriggered(action).
        QString action;
        // Gives up its width first when the row does not fit.
        bool elidable = false;
        // At the end of a row: stays when the row is cut.
        bool pinned = false;
        bool operator==(const Span &) const = default;
    };

    struct Segment {
        qint64 value = 0;
        Tone tone = Tone::Accent;
        bool operator==(const Segment &) const = default;
    };

    struct Bar {
        qint64 total = 0;
        // Shares of total, drawn from the start of the bar; a panel keeps their number and order between updates.
        QList<Segment> segments;
        // Beside the bar, e.g. "60%".
        QString caption;
        QString toolTip;
        bool operator==(const Bar &) const = default;
    };

    struct Row {
        QList<Span> spans;
        // Set: the row shows this bar and its caption, and spans is empty.
        std::optional<Bar> bar;
        bool operator==(const Row &) const = default;
    };

    // The panel and its phase. A new key fades the old content out and the new one in.
    QString key;
    QList<Row> rows;
    QString toolTip;

    bool isEmpty() const { return rows.isEmpty(); }
    bool operator==(const DataViewContent &) const = default;
};
