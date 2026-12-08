#include "monitor_plot_widget.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QFontMetrics>
#include <QToolTip>
#include <algorithm>
#include <cmath>
#include <limits>

#include "core/plot_axes_math.h"

using namespace plotmath;

namespace {
constexpr QRgb kPalette[] = {
    0x4a90e2, 0xB0543A, 0x3AA054, 0xD09030,
    0x8A54B0, 0x30A0A0, 0xC23A3A, 0x7070A0
};
constexpr int kPaletteSize = int(sizeof(kPalette) / sizeof(kPalette[0]));

constexpr int kLeftPad = 60;
constexpr int kRightPad = 12;
constexpr int kBottomPad = 40;
constexpr int kHoverRadiusPx = 12;

// Log scale needs strictly positive values.
bool allPositive(const std::vector<float>& ys) {
    for (float y : ys)
        if (std::isfinite(y) && y <= 0.0f) return false;
    return true;
}

QString logTickLabel(float logV) {
    const float r = std::round(logV);
    if (std::abs(logV - r) > 1e-4f) return QString::number(std::pow(10.0, logV), 'g', 3);
    const int e = int(r);
    if (e == 0) return QStringLiteral("1");
    if (e == 1) return QStringLiteral("10");
    if (e == -1) return QStringLiteral("0.1");
    return QStringLiteral("1e%1").arg(e);
}
} // namespace

QColor monitorSeriesColor(int index) {
    const int n = kPaletteSize;
    return QColor(kPalette[((index % n) + n) % n]);
}

MonitorPlotWidget::MonitorPlotWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    // Click to focus so the keyboard shortcuts (mode switch, Esc, arrows) work.
    setFocusPolicy(Qt::ClickFocus);
    setMinimumHeight(200);
}

int MonitorPlotWidget::seriesIndex(const QString& name) const {
    for (int i = 0; i < m_series.size(); ++i)
        if (m_series[i].name == name) return i;
    return -1;
}

void MonitorPlotWidget::clear() {
    m_series.clear();
    // Hover indices survive data updates too (append-only series keep their
    // indexing; bounds are revalidated where the hover is drawn). Panel::clear() empties
    // the series, which makes the readout go blank on its own.
    // The user's zoom survives data updates (a live plot must not reset it on
    // every sample); double-click or resetView() clears it.
    update();
}

void MonitorPlotWidget::setSeries(const QString& name, const std::vector<float>& xs, const std::vector<float>& ys) {
    int idx = seriesIndex(name);
    if (idx < 0) {
        Series s;
        s.name = name;
        s.color = monitorSeriesColor(m_series.size());
        s.xs = xs;
        s.ys = ys;
        s.allPositive = allPositive(ys);
        m_series.push_back(s);
    } else {
        m_series[idx].xs = xs;
        m_series[idx].ys = ys;
        m_series[idx].allPositive = allPositive(ys);
    }
    refreshEffectiveLog();
    update();
}

void MonitorPlotWidget::appendPoint(const QString& name, float x, float y) {
    int idx = seriesIndex(name);
    if (idx < 0) {
        Series s;
        s.name = name;
        s.color = monitorSeriesColor(m_series.size());
        s.xs.push_back(x);
        s.ys.push_back(y);
        s.allPositive = allPositive(s.ys);
        m_series.push_back(s);
    } else {
        m_series[idx].xs.push_back(x);
        m_series[idx].ys.push_back(y);
        if (std::isfinite(y) && y <= 0.0f) m_series[idx].allPositive = false;
    }
    refreshEffectiveLog();
    update();
}

void MonitorPlotWidget::removeSeries(const QString& name) {
    int idx = seriesIndex(name);
    if (idx >= 0) m_series.remove(idx);
    m_hoverSeries = -1;
    m_hoverIndex = -1;
    refreshEffectiveLog();
    update();
}

void MonitorPlotWidget::setLogScale(bool on) {
    if (m_logScale == on) return;
    m_logScale = on;
    refreshEffectiveLog();
    // The stored view is in display space, which may just have changed.
    m_hasView = false;
    update();
}

void MonitorPlotWidget::refreshEffectiveLog() {
    bool allPositive = true;
    for (const auto& s : m_series) {
        if (!s.visible) continue;
        if (!s.allPositive) { allPositive = false; break; }
    }
    const bool effective = m_logScale && allPositive;
    if (effective == m_effectiveLog) return;
    m_effectiveLog = effective;
    m_hasView = false; // display space changed
}

void MonitorPlotWidget::setLegendVisible(bool on) {
    m_legendVisible = on;
    update();
}

void MonitorPlotWidget::setSeriesVisible(const QString& series, bool on) {
    int idx = seriesIndex(series);
    if (idx >= 0) {
        m_series[idx].visible = on;
        refreshEffectiveLog();
        update();
    }
}

void MonitorPlotWidget::setManualYRange(bool autoRange, float ymin, float ymax) {
    m_autoY = autoRange;
    m_yMinManual = ymin;
    m_yMaxManual = ymax;
    update();
}

void MonitorPlotWidget::setManualXRange(bool autoRange, float xmin, float xmax) {
    m_autoX = autoRange;
    m_xMinManual = std::min(xmin, xmax);
    m_xMaxManual = std::max(xmin, xmax);
    update();
}

void MonitorPlotWidget::setTitle(const QString& title) {
    m_title = title;
    update();
}

void MonitorPlotWidget::setXAxisLabel(const QString& label) {
    m_xLabel = label;
    update();
}

void MonitorPlotWidget::setGridVisible(bool on) {
    m_gridVisible = on;
    update();
}

void MonitorPlotWidget::setMinorGridVisible(bool on) {
    m_minorGridVisible = on;
    update();
}

void MonitorPlotWidget::setGridOpacity(float opacity) {
    m_gridOpacity = std::clamp(opacity, 0.0f, 1.0f);
    update();
}

void MonitorPlotWidget::resetView() {
    m_hasView = false;
    update();
}

MonitorPlotWidget::View MonitorPlotWidget::baseView() const {
    View v;
    for (const auto& s : m_series) {
        if (!s.visible || s.xs.empty() || s.ys.empty()) continue;
        const size_t n = std::min(s.xs.size(), s.ys.size());
        for (size_t i = 0; i < n; ++i) {
            const float x = s.xs[i];
            const float y = s.ys[i];
            if (!std::isfinite(x) || !std::isfinite(y)) continue;
            const float yy = m_effectiveLog ? std::log10(std::max(y, 1e-30f)) : y;
            if (!v.hasData) { v.xMin = v.xMax = x; v.yMin = v.yMax = yy; v.hasData = true; }
            else {
                v.xMin = std::min(v.xMin, x); v.xMax = std::max(v.xMax, x);
                v.yMin = std::min(v.yMin, yy); v.yMax = std::max(v.yMax, yy);
            }
        }
    }
    if (v.hasData && !m_autoY) {
        float lo = m_yMinManual, hi = m_yMaxManual;
        if (m_effectiveLog) { lo = std::log10(std::max(lo, 1e-30f)); hi = std::log10(std::max(hi, 1e-30f)); }
        v.yMin = lo; v.yMax = hi;
    }
    if (v.hasData && !m_autoX) {
        v.xMin = m_xMinManual;
        v.xMax = m_xMaxManual;
    }
    if (std::abs(v.xMax - v.xMin) < 1e-12f) v.xMax = v.xMin + 1;
    if (std::abs(v.yMax - v.yMin) < 1e-12f) { v.yMin -= 0.5f; v.yMax += 0.5f; }

    const int top = 20; // title row only; the legend overlays the frame
    v.frame = QRect(kLeftPad, top, width() - kLeftPad - kRightPad, height() - top - kBottomPad);
    return v;
}

MonitorPlotWidget::View MonitorPlotWidget::computeView() const {
    View v = baseView();
    if (m_hasView) { v.xMin = m_viewXMin; v.xMax = m_viewXMax; v.yMin = m_viewYMin; v.yMax = m_viewYMax; }
    if (std::abs(v.xMax - v.xMin) < 1e-12f) v.xMax = v.xMin + 1;
    if (std::abs(v.yMax - v.yMin) < 1e-12f) { v.yMin -= 0.5f; v.yMax += 0.5f; }
    return v;
}

void MonitorPlotWidget::clampToData(float& lo, float& hi, float dataLo, float dataHi) {
    double dlo = lo, dhi = hi;
    clampView(dlo, dhi, dataLo, dataHi);
    lo = float(dlo); hi = float(dhi);
}

float MonitorPlotWidget::mapX(float x, const View& v) const {
    return v.frame.left() + (x - v.xMin) / (v.xMax - v.xMin) * v.frame.width();
}

float MonitorPlotWidget::mapY(float y, const View& v) const {
    const float yy = m_effectiveLog ? std::log10(std::max(y, 1e-30f)) : y;
    return v.frame.bottom() - (yy - v.yMin) / (v.yMax - v.yMin) * v.frame.height();
}

void MonitorPlotWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), palette().color(QPalette::Window));

    const View v = computeView();
    if (!v.hasData) {
        p.setPen(palette().color(QPalette::WindowText));
        QFont f = p.font(); f.setItalic(true); p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, tr("No monitor data"));
        return;
    }
    const QRect& frame = v.frame;
    if (frame.width() <= 0 || frame.height() <= 0) return;

    const QColor textColor = palette().color(QPalette::WindowText);
    QColor gridMajor = textColor;
    gridMajor.setAlpha(int(std::clamp(m_gridOpacity, 0.0f, 1.0f) * 60.0f));
    QColor gridMinor = textColor;
    gridMinor.setAlpha(int(std::clamp(m_gridOpacity, 0.0f, 1.0f) * 22.0f));

    // X ticks: data space is always linear.
    const AxisTicks xAxis = linearAxisTicks(v.xMin, v.xMax, 5, 5);
    const std::vector<double>& xMajor = xAxis.major;
    const std::vector<double>& xMinor = xAxis.minor;

    // Y ticks: decade-aware in log mode, nice linear otherwise.
    struct YTick { float val; bool major; QString label; };
    std::vector<YTick> yTicks;
    if (m_effectiveLog) {
        for (const LogTick& t : logTicks(v.yMin, v.yMax))
            yTicks.push_back({float(t.logV), t.major, t.major ? logTickLabel(float(t.logV)) : QString()});
    } else {
        const AxisTicks yAxis = linearAxisTicks(v.yMin, v.yMax, 5, 5);
        for (double t : yAxis.major)
            yTicks.push_back({float(t), true, QString::number(t, 'g', 4)});
        for (double t : yAxis.minor)
            yTicks.push_back({float(t), false, QString()});
    }

    // Grid: minor lines follow Grid + Minor-grid toggles (axis tick marks
    // below are always drawn); minor first so a major wins where they coincide.
    if (m_gridVisible && m_minorGridVisible) {
        p.setPen(QPen(gridMinor, 1));
        for (double t : xMinor) {
            const int x = int(mapX(float(t), v));
            p.drawLine(x, frame.top(), x, frame.bottom());
        }
        // Full minor grid lines only up to 10 log decades; beyond that
        // they mush together, so minors become axis tick marks (below).
        const bool minorFullLines = !m_effectiveLog || (v.yMax - v.yMin) <= 10.0f;
        if (minorFullLines) {
            for (const YTick& t : yTicks) {
                if (t.major) continue;
                const int y = int(mapY(m_effectiveLog ? std::pow(10.0f, t.val) : t.val, v));
                p.drawLine(frame.left(), y, frame.right(), y);
            }
        }
    }
    if (m_gridVisible) {
        p.setPen(QPen(gridMajor, 1));
        for (double t : xMajor) {
            const int x = int(mapX(float(t), v));
            p.drawLine(x, frame.top(), x, frame.bottom());
        }
        for (const YTick& t : yTicks) {
            if (!t.major) continue;
            const int y = int(mapY(m_effectiveLog ? std::pow(10.0f, t.val) : t.val, v));
            p.drawLine(frame.left(), y, frame.right(), y);
        }
    }
    p.setPen(QPen(textColor, 1));
    p.drawRect(frame);

    // Tick labels
    QFont small = p.font(); small.setPointSize(small.pointSize() - 1); p.setFont(small);
    QFontMetrics fm(small);
    for (const YTick& t : yTicks) {
        const int y = int(mapY(m_effectiveLog ? std::pow(10.0f, t.val) : t.val, v));
        if (!t.major) {
            // Minor axis tick mark (visible even when full minor grid lines
            // are suppressed over many log decades). Axis ticks use a muted
            // text colour, not the faint grid colour; pen is reset below.
            {
                QColor tickCol = textColor;
                tickCol.setAlpha(150);
                p.setPen(QPen(tickCol, 1));
                p.drawLine(frame.left() - 5, y, frame.left(), y);
            }
            continue;
        }
        p.setPen(textColor);
        p.drawText(QRect(0, y - 8, kLeftPad - 6, 16), Qt::AlignRight | Qt::AlignVCenter, t.label);
    }
    p.setPen(textColor);
    for (double t : xMajor) {
        const int x = int(mapX(float(t), v));
        const QString txt = QString::number(t, 'g', 4);
        p.drawText(QRect(x - 30, frame.bottom() + 2, 60, kBottomPad - 18),
                   Qt::AlignHCenter | Qt::AlignTop, txt);
    }
    // X axis tick marks along the frame edge (minors follow the minor-grid pref).
    p.setPen(textColor);
    for (double t : xMajor) {
        const int x = int(mapX(float(t), v));
        p.drawLine(x, frame.bottom(), x, frame.bottom() + 5);
    }
    {
        QColor tickCol = textColor;
        tickCol.setAlpha(150);
        p.setPen(QPen(tickCol, 1));
        for (double t : xMinor) {
            const int x = int(mapX(float(t), v));
            p.drawLine(x, frame.bottom(), x, frame.bottom() + 3);
        }
        p.setPen(textColor);
    }
    if (!m_xLabel.isEmpty()) {
        p.drawText(QRect(frame.left(), frame.bottom() + 20, frame.width(), 16),
                   Qt::AlignHCenter | Qt::AlignTop, m_xLabel);
    }

    // Series lines, clipped to the frame: after a zoom the path extends far
    // past the plot area and must never paint over the axes or labels.
    p.save();
    p.setClipRect(frame.adjusted(1, 1, -1, -1));
    for (const auto& s : m_series) {
        if (!s.visible || s.xs.size() < 2) continue;
        QPainterPath path;
        bool pen = false;
        const size_t n = std::min(s.xs.size(), s.ys.size());
        for (size_t i = 0; i < n; ++i) {
            const float x = s.xs[i], y = s.ys[i];
            if (!std::isfinite(x) || !std::isfinite(y)) { pen = false; continue; }
            const int px = int(mapX(x, v)), py = int(mapY(y, v));
            if (!pen) { path.moveTo(px, py); pen = true; } else path.lineTo(px, py);
        }
        p.setPen(QPen(s.color, 2));
        p.drawPath(path);
    }
    p.restore();

    // Hover readout: crosshair + sample value at the nearest point.
    if (m_hoverSeries >= 0 && m_hoverSeries < m_series.size()) {
        const Series& s = m_series[m_hoverSeries];
        if (s.visible && m_hoverIndex >= 0 && m_hoverIndex < (int)s.xs.size()
            && m_hoverIndex < (int)s.ys.size()) {
            const int px = int(mapX(s.xs[m_hoverIndex], v));
            const int py = int(mapY(s.ys[m_hoverIndex], v));
            QColor hl = s.color; hl.setAlpha(120);
            p.setPen(QPen(hl, 1, Qt::DashLine));
            p.drawLine(px, frame.top(), px, frame.bottom());
            p.drawLine(frame.left(), py, frame.right(), py);
            p.setPen(QPen(s.color, 1));
            p.setBrush(s.color);
            p.drawEllipse(QPoint(px, py), 4, 4);
            p.setBrush(Qt::NoBrush);

            const QString text = QString("%1: x=%2  y=%3")
                .arg(s.name)
                .arg(QString::number(s.xs[m_hoverIndex], 'g', 6),
                     QString::number(s.ys[m_hoverIndex], 'g', 6));
            const int tw = fm.horizontalAdvance(text) + 10;
            int tx = px + 10, ty = py - 22;
            if (tx + tw > frame.right()) tx = px - tw - 10;
            if (ty < frame.top()) ty = py + 6;
            QRect tr(tx, ty, tw, 18);
            p.setPen(QPen(gridMajor, 1));
            p.setBrush(palette().color(QPalette::ToolTipBase));
            p.drawRect(tr);
            p.setBrush(Qt::NoBrush);
            p.setPen(palette().color(QPalette::ToolTipText));
            p.drawText(tr.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, text);
        }
    }

    // Legend: vertical overlay box inside the frame; rows rebuilt every
    // paint from the series. Click toggles (press/release glue below).
    if (m_legendVisible) {
        std::vector<LegendEntry> entries;
        entries.reserve(m_series.size());
        for (int si = 0; si < m_series.size(); ++si) {
            const auto& sr = m_series[si];
            entries.push_back({sr.name, sr.color, false, !sr.visible, si});
        }
        m_legend.setEntries(std::move(entries));
        p.setFont(small);
        m_legend.layout(frame, fm);
        m_legend.draw(p, palette());
    }

    // Title
    QFont tf = p.font(); tf.setBold(true); p.setFont(tf);
    QString title = m_title.isEmpty() ? tr("Monitor") : m_title;
    if (m_effectiveLog) title = tr("%1 (log scale)").arg(title);
    else if (m_logScale) title = tr("%1 (linear: non-positive data)").arg(title);
    p.drawText(QRect(frame.left(), 0, frame.width(), 18), Qt::AlignCenter, title);
}

void MonitorPlotWidget::mouseMoveEvent(QMouseEvent* e) {
    if (m_legendPressActive) {
        if (!m_legendDragging && (e->pos() - m_legendPressPos).manhattanLength() > 3)
            m_legendDragging = true;
        if (m_legendDragging) {
            m_legend.dragBy(e->pos() - m_legendLastPos);
            m_legendLastPos = e->pos();
            setCursor(Qt::ClosedHandCursor);
            m_hoverSeries = -1;
            m_hoverIndex = -1;
            update();
        }
        return;
    }
    if (m_panning) {
        m_hoverSeries = -1;
        m_hoverIndex = -1;
        const View v = computeView();
        const View data = baseView();
        if (v.frame.width() > 0 && v.frame.height() > 0) {
            const QPoint d = e->pos() - m_panStart;
            const float xspan = m_panXMax - m_panXMin;
            const float yspan = m_panYMax - m_panYMin;
            m_viewXMin = m_panXMin - d.x() * xspan / v.frame.width();
            m_viewXMax = m_panXMax - d.x() * xspan / v.frame.width();
            m_viewYMin = m_panYMin + d.y() * yspan / v.frame.height();
            m_viewYMax = m_panYMax + d.y() * yspan / v.frame.height();
            clampToData(m_viewXMin, m_viewXMax, data.xMin, data.xMax);
            clampToData(m_viewYMin, m_viewYMax, data.yMin, data.yMax);
            m_hasView = true;
            update();
        }
        return;
    }

    const View v = computeView();
    m_hoverSeries = -1;
    m_hoverIndex = -1;
    if (m_legendVisible && m_legend.contains(e->pos())) {
        const int idx = m_legend.entryIndexAt(e->pos());
        setCursor(idx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        if (idx >= 0 && m_legend.isElided(idx))
            QToolTip::showText(e->globalPosition().toPoint(),
                               QString("<qt><p style=\"width:300px\">%1</p></qt>").arg(m_series[idx].name.toHtmlEscaped()), this);
        else
            QToolTip::hideText();
        m_hoverSeries = -1;
        m_hoverIndex = -1;
        update();
        return;
    }
    QToolTip::hideText();
    setCursor(Qt::ArrowCursor);
    if (v.hasData && v.frame.contains(e->pos())) {
        double best = double(kHoverRadiusPx) * kHoverRadiusPx;
        for (int si = 0; si < m_series.size(); ++si) {
            const Series& s = m_series[si];
            if (!s.visible) continue;
            const size_t n = std::min(s.xs.size(), s.ys.size());
            for (size_t i = 0; i < n; ++i) {
                if (!std::isfinite(s.xs[i]) || !std::isfinite(s.ys[i])) continue;
                const float px = mapX(s.xs[i], v), py = mapY(s.ys[i], v);
                // Only points actually inside the (possibly zoomed) frame are
                // candidates; a clipped-off point would show a stray marker.
                if (!v.frame.contains(QPoint(int(px), int(py)))) continue;
                const double dx = px - e->pos().x(), dy = py - e->pos().y();
                const double d2 = dx * dx + dy * dy;
                if (d2 < best) { best = d2; m_hoverSeries = si; m_hoverIndex = int(i); }
            }
        }
    }
    update();
}

void MonitorPlotWidget::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) {
        // The legend box wins over panning: press inside it may drag the
        // box or (on a clean click) toggle the pressed row's series.
        if (m_legendVisible && m_legend.contains(e->pos())) {
            m_legendPressActive = true;
            m_legendDragging = false;
            m_legendPressPos = e->pos();
            m_legendLastPos = e->pos();
            m_legendPressEntry = m_legend.entryIndexAt(e->pos());
            e->accept();
            return;
        }
        const View v = computeView();
        if (v.hasData) {
            m_panning = true;
            m_panStart = e->pos();
            m_panXMin = v.xMin; m_panXMax = v.xMax;
            m_panYMin = v.yMin; m_panYMax = v.yMax;
            setCursor(Qt::ClosedHandCursor);
        }
    }
    QWidget::mousePressEvent(e);
}

void MonitorPlotWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (m_legendPressActive && e->button() == Qt::LeftButton) {
        const bool wasDrag = m_legendDragging;
        const int pressEntry = m_legendPressEntry;
        m_legendPressActive = false;
        m_legendDragging = false;
        setCursor(Qt::ArrowCursor);
        if (wasDrag) {
            emit legendMoved();
        } else if (pressEntry >= 0 && pressEntry < (int)m_series.size()
                   && m_legend.entryIndexAt(e->pos()) == pressEntry) {
            emit seriesVisibilityToggled(m_series[pressEntry].name, !m_series[pressEntry].visible);
        }
        e->accept();
        return;
    }
    if (m_panning && e->button() == Qt::LeftButton) {
        m_panning = false;
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseReleaseEvent(e);
}

void MonitorPlotWidget::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) resetView();
    QWidget::mouseDoubleClickEvent(e);
}

void MonitorPlotWidget::wheelEvent(QWheelEvent* e) {
    const View v = computeView();
    if (!v.hasData) return;
    if (m_legendVisible && m_legend.contains(e->position().toPoint())) {
        m_legend.scrollBy(e->angleDelta().y() > 0 ? -3 : 3);
        update();
        e->accept();
        return;
    }
    m_hoverSeries = -1;
    m_hoverIndex = -1;
    const QPointF pos = e->position();
    if (!v.frame.contains(pos.toPoint())) return;
    const float fx = std::clamp(float(pos.x() - v.frame.left()) / v.frame.width(), 0.0f, 1.0f);
    const float fy = std::clamp(float(v.frame.bottom() - pos.y()) / v.frame.height(), 0.0f, 1.0f);
    const float ax = v.xMin + fx * (v.xMax - v.xMin);
    const float ay = v.yMin + fy * (v.yMax - v.yMin);
    const float factor = e->angleDelta().y() > 0 ? 0.8f : 1.25f;
    m_viewXMin = ax + (v.xMin - ax) * factor;
    m_viewXMax = ax + (v.xMax - ax) * factor;
    m_viewYMin = ay + (v.yMin - ay) * factor;
    m_viewYMax = ay + (v.yMax - ay) * factor;
    // Keep a floor on the span so repeated zoom-in cannot collapse the view.
    const float minSpan = 1e-9f * std::max(1.0f, std::abs(ax) + std::abs(ay));
    if (m_viewXMax - m_viewXMin < minSpan) { m_viewXMin = ax - minSpan; m_viewXMax = ax + minSpan; }
    if (m_viewYMax - m_viewYMin < minSpan) { m_viewYMin = ay - minSpan; m_viewYMax = ay + minSpan; }
    // Zooming out stops at the data bounds instead of drifting into empty space.
    const View data = baseView();
    clampToData(m_viewXMin, m_viewXMax, data.xMin, data.xMax);
    clampToData(m_viewYMin, m_viewYMax, data.yMin, data.yMax);
    m_hasView = true;
    update();
    e->accept();
}

void MonitorPlotWidget::leaveEvent(QEvent* e) {
    m_hoverSeries = -1;
    m_hoverIndex = -1;
    update();
    QWidget::leaveEvent(e);
}

void MonitorPlotWidget::keyPressEvent(QKeyEvent* e) {
    switch (e->key()) {
    case Qt::Key_Escape:
        resetView();
        e->accept();
        return;
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
        stepHover(e->key());
        e->accept();
        return;
    default:
        break;
    }
    QWidget::keyPressEvent(e);
}

void MonitorPlotWidget::stepHover(int key) {
    if (m_series.isEmpty()) return;
    // Start from the hovered series, else the first visible one.
    int si = m_hoverSeries;
    if (si < 0 || si >= m_series.size() || !m_series[si].visible || m_series[si].xs.empty()) {
        si = -1;
        for (int i = 0; i < m_series.size(); ++i)
            if (m_series[i].visible && !m_series[i].xs.empty()) { si = i; break; }
    }
    if (si < 0) return;

    if (key == Qt::Key_Up || key == Qt::Key_Down) {
        const int dir = key == Qt::Key_Down ? 1 : -1;
        for (int n = 1; n <= m_series.size(); ++n) {
            const int cand = ((si + dir * n) % m_series.size() + m_series.size()) % m_series.size();
            if (!m_series[cand].visible || m_series[cand].xs.empty()) continue;
            si = cand;
            break;
        }
    }

    const int n = int(std::min(m_series[si].xs.size(), m_series[si].ys.size()));
    if (n <= 0) return;
    if (m_hoverSeries != si || m_hoverIndex < 0) m_hoverIndex = n / 2;
    else if (key == Qt::Key_Right) m_hoverIndex = std::min(m_hoverIndex + 1, n - 1);
    else if (key == Qt::Key_Left) m_hoverIndex = std::max(m_hoverIndex - 1, 0);
    m_hoverIndex = std::clamp(m_hoverIndex, 0, n - 1);
    m_hoverSeries = si;
    update();
}

