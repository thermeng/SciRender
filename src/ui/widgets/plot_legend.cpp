#include "plot_legend.h"

#include <QPainter>

#include <algorithm>

namespace {
float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
} // namespace

void PlotLegend::setEntries(std::vector<LegendEntry> entries) {
    m_entries = std::move(entries);
    // Scroll clamps against the last layout's visible-row count; shrink
    // eagerly so a stale offset past the new end never shows blanks.
    if (m_visibleRows > 0) {
        const int maxScroll = std::max(0, (int)m_entries.size() - m_visibleRows);
        m_scroll = std::clamp(m_scroll, 0, maxScroll);
    }
}

QRect PlotLegend::layout(const QRect& frame, const QFontMetrics& fm) {
    m_frame = frame;
    m_rows.clear();
    if (m_entries.empty() || frame.width() <= 0 || frame.height() <= 0) {
        m_box = QRect();
        m_visibleRows = 0;
        return m_box;
    }
    const int maxBoxW = 320; // fixed cap: legend size independent of chart size
    const int textMaxW = std::max(10, maxBoxW - (2 * kPadX + kSwatchW + kGap));
    int widest = 0;
    for (const auto& e : m_entries)
        widest = std::max(widest, fm.horizontalAdvance(e.label));
    const int boxW = std::min(maxBoxW, 2 * kPadX + kSwatchW + kGap + widest);
    const int wantH = 2 * kPadY + kRowH * (int)m_entries.size();
    const int boxH = std::min(wantH, kMaxBoxH);
    m_visibleRows = std::max(0, (boxH - 2 * kPadY) / kRowH);
    const int maxScroll = std::max(0, (int)m_entries.size() - m_visibleRows);
    m_scroll = std::clamp(m_scroll, 0, maxScroll);

    int x = frame.x();
    if (boxW < frame.width())
        x += int(clamp01(float(m_pos.x())) * (frame.width() - boxW));
    int y = frame.y();
    if (boxH < frame.height())
        y += int(clamp01(float(m_pos.y())) * (frame.height() - boxH));
    m_box = QRect(x, y, boxW, boxH);

    for (int r = 0; r < m_visibleRows; ++r) {
        const int ei = m_scroll + r;
        if (ei >= (int)m_entries.size()) break;
        const LegendEntry& e = m_entries[ei];
        const bool elided = fm.horizontalAdvance(e.label) > textMaxW;
        Row row;
        row.rect = QRect(x, y + kPadY + r * kRowH, boxW, kRowH);
        row.entryIdx = ei;
        row.text = elided ? fm.elidedText(e.label, Qt::ElideRight, textMaxW) : e.label;
        row.elided = elided;
        m_rows.push_back(std::move(row));
    }
    return m_box;
}

void PlotLegend::draw(QPainter& p, const QPalette& palette) const {
    if (m_box.isEmpty() || m_rows.empty()) return;
    p.save();
    QColor bg = palette.color(QPalette::Window);
    bg.setAlpha(215);
    QColor border = palette.color(QPalette::WindowText);
    border.setAlpha(90);
    p.setPen(QPen(border, 1));
    p.setBrush(bg);
    p.drawRoundedRect(m_box.adjusted(0, 0, -1, -1), 4, 4);
    for (const Row& row : m_rows) {
        const LegendEntry& e = m_entries[row.entryIdx];
        QColor col = e.color;
        if (e.hidden) col.setAlpha(90);
        const int sx = m_box.x() + kPadX;
        const int sy = row.rect.center().y();
        p.setPen(QPen(col, 2, (e.dashed || e.hidden) ? Qt::DashLine : Qt::SolidLine));
        p.drawLine(sx, sy, sx + kSwatchW, sy);
        p.setPen(e.hidden ? palette.color(QPalette::PlaceholderText)
                          : palette.color(QPalette::WindowText));
        p.drawText(QRect(sx + kSwatchW + kGap, row.rect.y(),
                         m_box.right() - (sx + kSwatchW + kGap) - kPadX, kRowH),
                   Qt::AlignLeft | Qt::AlignVCenter, row.text);
    }
    // Scrollbar thumb when entries overflow the box.
    if ((int)m_entries.size() > m_visibleRows && m_visibleRows > 0) {
        const int trackX = m_box.right() - kPadX - 4;
        const int trackY = m_box.y() + kPadY;
        const int trackH = m_box.height() - 2 * kPadY;
        const int maxScroll = std::max(1, (int)m_entries.size() - m_visibleRows);
        const int thumbH = std::max(8, trackH * m_visibleRows / (int)m_entries.size());
        const int thumbY = trackY + (trackH - thumbH) * m_scroll / maxScroll;
        QColor thumb = palette.color(QPalette::WindowText);
        thumb.setAlpha(110);
        p.setPen(Qt::NoPen);
        p.setBrush(thumb);
        p.drawRoundedRect(QRect(trackX, thumbY, 4, thumbH), 2, 2);
    }
    p.restore();
}

int PlotLegend::entryIndexAt(const QPoint& pos) const {
    for (const Row& row : m_rows)
        if (row.rect.contains(pos)) return row.entryIdx;
    return -1;
}

int PlotLegend::entryIdAt(const QPoint& pos) const {
    const int idx = entryIndexAt(pos);
    return idx >= 0 ? m_entries[idx].id : -1;
}

bool PlotLegend::isElided(int entryIdx) const {
    for (const Row& row : m_rows)
        if (row.entryIdx == entryIdx) return row.elided;
    return false;
}

void PlotLegend::scrollBy(int rows) {
    const int maxScroll = std::max(0, (int)m_entries.size() - m_visibleRows);
    m_scroll = std::clamp(m_scroll + rows, 0, maxScroll);
}

void PlotLegend::setPosition(QPointF f) {
    m_pos = QPointF(clamp01(float(f.x())), clamp01(float(f.y())));
}

void PlotLegend::dragBy(const QPoint& deltaPx) {
    const int dxRange = m_frame.width() - m_box.width();
    const int dyRange = m_frame.height() - m_box.height();
    if (dxRange > 0)
        m_pos.setX(clamp01(float(m_pos.x() + double(deltaPx.x()) / dxRange)));
    if (dyRange > 0)
        m_pos.setY(clamp01(float(m_pos.y() + double(deltaPx.y()) / dyRange)));
}
