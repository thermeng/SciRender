#pragma once

// Shared inside-frame legend overlay for the plot canvases: a vertical
// stack of swatch+label rows drawn inside the plot frame, draggable by
// the user, with elided labels and wheel scrolling when entries
// overflow the frame height. Widgets own press/move/release/wheel glue
// and activation semantics; this class owns layout/draw/hit-testing
// and the frame-fraction position (resize-safe).

#include <QColor>
#include <QFontMetrics>
#include <QPalette>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QString>
#include <vector>

class QPainter;

struct LegendEntry {
    QString label;
    QColor color;
    bool dashed = false;
    bool hidden = false;
    int id = -1; // caller-defined: monitor series index, Line pinned index (-1 = display-only)
};

class PlotLegend {
public:
    void setEntries(std::vector<LegendEntry> entries);
    const std::vector<LegendEntry>& entries() const { return m_entries; }
    bool empty() const { return m_entries.empty(); }

    // Compute box + row rects for the frame. Call once per paint before
    // draw()/hit-testing, with the same font the rows are drawn in.
    QRect layout(const QRect& frame, const QFontMetrics& fm);
    void draw(QPainter& p, const QPalette& palette) const;

    bool contains(const QPoint& pos) const { return m_box.contains(pos); }
    int entryIndexAt(const QPoint& pos) const; // index into entries(), -1 if none
    int entryIdAt(const QPoint& pos) const;    // entries()[idx].id, -1 if none
    bool isElided(int entryIdx) const;

    void scrollBy(int rows);
    int scrollOffset() const { return m_scroll; }

    QPointF position() const { return m_pos; }
    void setPosition(QPointF f);
    void dragBy(const QPoint& deltaPx);

    QRect box() const { return m_box; }

private:
    static constexpr int kRowH = 16;
    static constexpr int kMaxBoxH = 280; // fixed cap, independent of frame size
    static constexpr int kPadX = 6;
    static constexpr int kPadY = 4;
    static constexpr int kSwatchW = 14;
    static constexpr int kGap = 4;

    std::vector<LegendEntry> m_entries;
    QPointF m_pos{0.02, 0.02};
    int m_scroll = 0;
    QRect m_box;
    QRect m_frame;
    int m_visibleRows = 0;
    struct Row { QRect rect; int entryIdx; QString text; bool elided; };
    std::vector<Row> m_rows;
};
