#include "plot_widget.h"
#include "plot_tick_format.h"
#include <QPainter>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QToolTip>
#include <QFontMetrics>
#include <algorithm>
#include <cmath>

#include "core/plot_axes_math.h"

PlotWidget::PlotWidget(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setMinimumHeight(200);
    setFocusPolicy(Qt::ClickFocus);
}


void PlotWidget::resetView() {
    m_hasXView = false;
    m_x0 = m_dataMin;
    m_x1 = m_dataMax;
    m_hoverBin = -1;
    update();
}

void PlotWidget::setHistogram(const std::vector<uint32_t>& bins, float dataMin, float dataMax,
                               const QString& fieldName, size_t numValues) {
    m_bins = bins;
    m_dataMin = dataMin;
    m_dataMax = dataMax;
    m_fieldName = fieldName;
    m_numValues = numValues;
    m_maxBin = 0;
    for (auto v : m_bins) m_maxBin = std::max(m_maxBin, v);
    m_hoverBin = -1;
    // Zoom survives data refresh (live-refresh invariant), clamped inside.
    if (m_hasXView) {
        double d0 = m_x0, d1 = m_x1;
        plotmath::clampView(d0, d1, m_dataMin, m_dataMax);
        m_x0 = float(d0); m_x1 = float(d1);
    } else {
        m_x0 = m_dataMin; m_x1 = m_dataMax;
    }
    update();
}

void PlotWidget::clear() {
    m_bins.clear();
    m_maxBin = 0;
    m_hoverBin = -1;
    update();
}

void PlotWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), palette().color(QPalette::Window));

    if (m_bins.empty()) {
        p.setPen(palette().color(QPalette::WindowText));
        QFont f = p.font(); f.setItalic(true); p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, tr("No histogram data"));
        return;
    }

    // Layout
    m_plotRect = QRect(m_leftPad, m_topPad, width() - m_leftPad - m_rightPad, height() - m_topPad - m_bottomPad);
    if (m_plotRect.width() <= 0 || m_plotRect.height() <= 0) return;

    // Visible x domain (zoom window or full data range) + nice Y ticks.
    const float xLo = m_hasXView ? m_x0 : m_dataMin;
    const float xHi = m_hasXView ? m_x1 : m_dataMax;
    const float xSpan = (xHi - xLo) > 0 ? (xHi - xLo) : 1.0f;
    const double maxBinD = (m_maxBin == 0) ? 1.0 : static_cast<double>(m_maxBin);
    const plotmath::AxisTicks yAxis = plotmath::linearAxisTicks(0.0, maxBinD, 4, 5);
    const std::vector<double>& yTicks = yAxis.major;

    // Grid: minor lines follow the Grid toggle like majors (axis tick
    // marks below are always drawn).
    if (m_gridVisible) {
        QColor minorCol = palette().color(QPalette::WindowText);
        minorCol.setAlpha(36);
        p.setPen(QPen(minorCol, 1, Qt::SolidLine));
        for (double tv : yAxis.minor) {
            int y = m_plotRect.bottom() - int((tv / maxBinD) * m_plotRect.height());
            p.drawLine(m_plotRect.left(), y, m_plotRect.right(), y);
        }
        for (int i = 0; i < 4; ++i) {
            for (int k = 1; k < 4; ++k) {
                const int x = m_plotRect.left() + (i * 4 + k) * m_plotRect.width() / 16;
                p.drawLine(x, m_plotRect.top(), x, m_plotRect.bottom());
            }
        }
    }
    if (m_gridVisible) {
        // Grid + axes — WindowText with moderate alpha for visibility in both themes (was palette(Mid) DotLine, too faint)
        QColor gridCol = palette().color(QPalette::WindowText);
        gridCol.setAlpha(72);
        p.setPen(QPen(gridCol, 1, Qt::SolidLine));
        for (double tv : yTicks) {
            int y = m_plotRect.bottom() - int((tv / maxBinD) * m_plotRect.height());
            p.drawLine(m_plotRect.left(), y, m_plotRect.right(), y);
        }
        // Vertical grid as well for better readability
        for (int i = 1; i < 4; ++i) {
            int x = m_plotRect.left() + i * m_plotRect.width() / 4;
            p.drawLine(x, m_plotRect.top(), x, m_plotRect.bottom());
        }
    }

    // Bars (clipped to the frame while zoomed)
    const int n = static_cast<int>(m_bins.size());
    if (n == 0) return;
    const double binW = (m_dataMax != m_dataMin) ? (double(m_dataMax - m_dataMin) / n) : 1.0;
    const double barWpx = (binW / xSpan) * m_plotRect.width();
    QColor barColor(0x4a, 0x90, 0xe2);
    QColor hoverColor(0xff, 0x8c, 0x00);
    p.save();
    p.setClipRect(m_plotRect);
    for (int i = 0; i < n; ++i) {
        const double binLo = double(m_dataMin) + i * binW;
        if (binLo + binW < xLo || binLo > xHi) continue;
        double h = (static_cast<double>(m_bins[i]) / maxBinD) * m_plotRect.height();
        double bx = m_plotRect.left() + ((binLo - xLo) / xSpan) * m_plotRect.width();
        QRectF bar(bx + 0.5, m_plotRect.bottom() - h, barWpx - 1.0, h);
        if (bar.height() < 0.5) continue;
        p.fillRect(bar, (i == m_hoverBin) ? hoverColor : barColor);
    }
    p.restore();
    p.setPen(QPen(palette().color(QPalette::WindowText), 1));
    p.drawRect(m_plotRect);

    // Axes labels
    p.setPen(palette().color(QPalette::WindowText));
    QFont small = p.font(); small.setPointSize(small.pointSize() - 1); p.setFont(small);
    QFontMetrics fm(small);
    // Y ticks (count)
    for (double tv : yTicks) {
        uint32_t val = static_cast<uint32_t>(std::round(tv));
        int y = m_plotRect.bottom() - int((tv / maxBinD) * m_plotRect.height());
        QString txt = QString::number(val);
        p.drawText(QRect(0, y - 8, m_leftPad - 4, 16), Qt::AlignRight | Qt::AlignVCenter, txt);
    }
    // X ticks (scalar value) — keep last/first label inside chart to avoid overflow
    for (int i = 0; i <= 4; ++i) {
        float v = xLo + xSpan * (i / 4.0f);
        int x = m_plotRect.left() + i * m_plotRect.width() / 4;
        QString txt = formatProbeValue(v, m_tickFormat);
        // Elide if too wide for the 60px slot
        txt = fm.elidedText(txt, Qt::ElideRight, 58);
        QRect r;
        int flags = Qt::AlignTop;
        if (i == 0) {
            r = QRect(x, m_plotRect.bottom() + 2, 60, m_bottomPad - 4);
            flags |= Qt::AlignLeft | Qt::AlignTop;
            // Keep strictly inside widget
            if (r.right() > width() - 2) r.moveRight(width() - 2);
        } else if (i == 4) {
            r = QRect(x - 60, m_plotRect.bottom() + 2, 60, m_bottomPad - 4);
            flags |= Qt::AlignRight | Qt::AlignTop;
            if (r.left() < m_leftPad) r.moveLeft(m_leftPad);
            // Ensure not spilling past right edge
            if (r.right() > width() - 2) r.moveRight(width() - 2);
        } else {
            r = QRect(x - 30, m_plotRect.bottom() + 2, 60, m_bottomPad - 4);
            flags |= Qt::AlignHCenter | Qt::AlignTop;
        }
        p.drawText(r, flags, txt);
    }
    // X axis tick marks: majors at label positions, minors subdivided.
    p.setPen(palette().color(QPalette::WindowText));
    for (int i = 0; i <= 4; ++i) {
        const int x = m_plotRect.left() + i * m_plotRect.width() / 4;
        p.drawLine(x, m_plotRect.bottom(), x, m_plotRect.bottom() + 5);
    }
    {
        QColor tickCol = palette().color(QPalette::WindowText);
        tickCol.setAlpha(150);
        p.setPen(QPen(tickCol, 1));
        for (int i = 0; i < 4; ++i) {
            for (int k = 1; k < 4; ++k) {
                const int x = m_plotRect.left() + (i * 4 + k) * m_plotRect.width() / 16;
                p.drawLine(x, m_plotRect.bottom(), x, m_plotRect.bottom() + 3);
            }
        }
    }
    // Title
    {
        QFont titleFont = p.font(); titleFont.setBold(true); p.setFont(titleFont);
        QString title = m_fieldName.isEmpty() ? tr("Histogram") : tr("Histogram: %1  (n=%2)").arg(m_fieldName).arg(m_numValues);
        p.drawText(QRect(m_plotRect.left(), 0, m_plotRect.width(), m_topPad), Qt::AlignCenter, title);
    }
}

void PlotWidget::mouseMoveEvent(QMouseEvent* event) {
    if (m_panning) {
        const QPoint d = event->pos() - m_panStart;
        const float span = m_panX1 - m_panX0;
        if (m_plotRect.width() > 0 && span > 0) {
            double nx0 = m_panX0 - double(d.x()) * span / m_plotRect.width();
            double nx1 = nx0 + span;
            plotmath::clampView(nx0, nx1, m_dataMin, m_dataMax);
            m_x0 = float(nx0); m_x1 = float(nx1); m_hasXView = true;
            update();
        }
        return;
    }
    if (m_bins.empty() || m_plotRect.width() <= 0) { m_hoverBin = -1; update(); return; }
    QPoint pos = event->pos();
    if (!m_plotRect.contains(pos)) { if (m_hoverBin != -1) { m_hoverBin = -1; update(); } return; }
    const float xLo = m_hasXView ? m_x0 : m_dataMin;
    const float xHi = m_hasXView ? m_x1 : m_dataMax;
    const float xSpan = (xHi - xLo) > 0 ? (xHi - xLo) : 1.0f;
    const double dataX = double(xLo) + (double(pos.x() - m_plotRect.left()) / m_plotRect.width()) * xSpan;
    const double binW = (m_dataMax != m_dataMin) ? (double(m_dataMax - m_dataMin) / (double)m_bins.size()) : 1.0;
    int bin = static_cast<int>((dataX - double(m_dataMin)) / binW);
    bin = std::clamp(bin, 0, static_cast<int>(m_bins.size()) - 1);
    if (bin != m_hoverBin) { m_hoverBin = bin; update(); }
    float binLo = m_dataMin + (m_dataMax - m_dataMin) * (bin / static_cast<float>(m_bins.size()));
    float binHi = m_dataMin + (m_dataMax - m_dataMin) * ((bin + 1) / static_cast<float>(m_bins.size()));
    QString tip = tr("Bin %1 [%2 .. %3): %4").arg(bin).arg(binLo, 0, 'g', 4).arg(binHi, 0, 'g', 4).arg(m_bins[bin]);
    QToolTip::showText(event->globalPosition().toPoint(), tip, this);
}

void PlotWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_plotRect.contains(event->pos()) && !m_bins.empty()) {
        m_panning = true;
        m_panStart = event->pos();
        m_panX0 = m_hasXView ? m_x0 : m_dataMin;
        m_panX1 = m_hasXView ? m_x1 : m_dataMax;
        m_hoverBin = -1;
        setCursor(Qt::ClosedHandCursor);
    }
}

void PlotWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_panning && event->button() == Qt::LeftButton) {
        m_panning = false;
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseReleaseEvent(event);
}

void PlotWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) resetView();
    QWidget::mouseDoubleClickEvent(event);
}

void PlotWidget::wheelEvent(QWheelEvent* event) {
    if (m_bins.empty() || m_plotRect.width() <= 0 || !m_plotRect.contains(event->position().toPoint())) return;
    const float fx = std::clamp(float(event->position().x() - m_plotRect.left()) / m_plotRect.width(), 0.0f, 1.0f);
    const float cx0 = m_hasXView ? m_x0 : m_dataMin;
    const float cx1 = m_hasXView ? m_x1 : m_dataMax;
    const float cursorX = cx0 + fx * (cx1 - cx0);
    const float factor = event->angleDelta().y() > 0 ? 0.8f : 1.25f;
    double nx0 = cursorX + (cx0 - cursorX) * factor;
    double nx1 = cursorX + (cx1 - cursorX) * factor;
    const double dataSpan = double(m_dataMax) - double(m_dataMin);
    if (dataSpan > 0 && nx1 - nx0 < dataSpan * 1e-4) {
        const double half = dataSpan * 5e-5;
        nx0 = cursorX - half; nx1 = cursorX + half;
    }
    plotmath::clampView(nx0, nx1, m_dataMin, m_dataMax);
    m_x0 = float(nx0); m_x1 = float(nx1); m_hasXView = true;
    m_hoverBin = -1;
    update();
    event->accept();
}

void PlotWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) { resetView(); event->accept(); return; }
    QWidget::keyPressEvent(event);
}

void PlotWidget::leaveEvent(QEvent*) {
    if (m_hoverBin != -1) { m_hoverBin = -1; update(); }
}

void PlotWidget::resizeEvent(QResizeEvent*) { update(); }
