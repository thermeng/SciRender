#include "line_plot_widget.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QToolTip>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

#include "core/plot_axes_math.h"

namespace {
// Curve colors: active solid blue, compare dashed rust, pinned palette cycles.
constexpr const QRgb kPinnedPalette[] = {
    0x3AA054, 0xD09030, 0x8A54B0, 0x30A0A0, 0xC23A3A, 0x7070A0
};
constexpr int kMaxPinnedLines = int(sizeof(kPinnedPalette) / sizeof(kPinnedPalette[0]));

// Log scale needs strictly positive values (finite ones; gaps are skipped).
bool allPositiveFinite(const std::vector<float>& ys) {
    for (float y : ys)
        if (std::isfinite(y) && y <= 0.0f) return false;
    return true;
}

// Same decade formatting MonitorPlotWidget uses for log tick labels.
QString logTickLabel(double logV) {
    const double r = std::round(logV);
    if (std::abs(logV - r) > 1e-4) return QString::number(std::pow(10.0, logV), 'g', 3);
    const int e = int(r);
    if (e == 0) return QStringLiteral("1");
    if (e == 1) return QStringLiteral("10");
    if (e == -1) return QStringLiteral("0.1");
    return QStringLiteral("1e%1").arg(e);
}
}

LinePlotWidget::LinePlotWidget(QWidget* p):QWidget(p){ setMouseTracking(true); setMinimumHeight(200); setFocusPolicy(Qt::ClickFocus); }

void LinePlotWidget::setData(const std::vector<float>& d, const std::vector<float>& v, float mn,float mx, const QString& f,int pl){
    m_dists=d; m_vals=v; m_vMin=mn; m_vMax=mx; m_field=f; m_placement=pl; clearHover(); update();
}
void LinePlotWidget::setCompareSeries(const std::vector<float>& vals, const QString& label){
    m_cVals = vals; m_cLabel = label; clearHover(); update();
}
void LinePlotWidget::setPinnedLines(std::vector<LineSeries> lines){
    m_pinned = std::move(lines); clearHover(); update();
}
void LinePlotWidget::clear(){
    m_dists.clear(); m_vals.clear(); m_cVals.clear(); m_pinned.clear(); clearHover(); update();
}

void LinePlotWidget::setManualXRange(bool autoRange, float xmin, float xmax) {
    m_autoX = autoRange;
    m_manualXMin = std::min(xmin, xmax);
    m_manualXMax = std::max(xmin, xmax);
    update();
}

void LinePlotWidget::setManualYRange(bool autoRange, float ymin, float ymax) {
    m_autoY = autoRange;
    m_manualYMin = std::min(ymin, ymax);
    m_manualYMax = std::max(ymin, ymax);
    update();
}

void LinePlotWidget::effectiveTWindow(float& t0, float& t1) const {
    t0 = 0.0f;
    t1 = 1.0f;
    if (!m_autoX && m_dists.size() >= 2) {
        const double dMin = m_dists.front(), dMax = m_dists.back();
        if (dMax - dMin > 1e-12) {
            double f0 = (m_manualXMin - dMin) / (dMax - dMin);
            double f1 = (m_manualXMax - dMin) / (dMax - dMin);
            plotmath::clampView(f0, f1, 0.0, 1.0);
            t0 = float(f0);
            t1 = float(f1);
        }
    }
    if (m_hasTView) { t0 = m_t0; t1 = m_t1; }
}

void LinePlotWidget::effectiveYRange(float& lo, float& hi, bool& logEff) const {
    lo = m_autoY ? m_vMin : m_manualYMin;
    hi = m_autoY ? m_vMax : m_manualYMax;
    if (hi - lo < 1e-12f) hi = lo + 1.0f;
    logEff = false;
    if (!m_logY) return;
    bool ok = allPositiveFinite(m_vals);
    if (ok && !m_cVals.empty()) ok = allPositiveFinite(m_cVals);
    if (ok) {
        for (const auto& ps : m_pinned) {
            if (!ps.hidden && !allPositiveFinite(ps.vals)) { ok = false; break; }
        }
    }
    if (!ok) return;
    float minPos = std::numeric_limits<float>::max();
    auto scanMin = [&minPos](const std::vector<float>& ys) {
        for (float y : ys)
            if (std::isfinite(y)) minPos = std::min(minPos, y);
    };
    scanMin(m_vals);
    if (!m_cVals.empty()) scanMin(m_cVals);
    for (const auto& ps : m_pinned) if (!ps.hidden) scanMin(ps.vals);
    // recomputeLine pads the range by 5%, which can dip lo below zero and
    // would defeat log scale; start at the smallest positive datum instead.
    if (minPos != std::numeric_limits<float>::max() && lo < minPos) lo = minPos;
    if (hi <= lo) hi = lo * 10.0f;
    if (hi - lo < 1e-30f) hi = lo + 1.0f;
    logEff = true;
}

void LinePlotWidget::clearHover() {
    m_hover = -1;
    m_hoverLine = -1;
    QToolTip::hideText();
}

void LinePlotWidget::resetView() {
    m_hasTView = false;
    m_t0 = 0.0f;
    m_t1 = 1.0f;
    clearHover();
    update();
}

void LinePlotWidget::paintEvent(QPaintEvent*){
    QPainter p(this); p.setRenderHint(QPainter::Antialiasing,true);
    p.fillRect(rect(), palette().color(QPalette::Window));
    if(m_dists.empty()||m_vals.empty()){ p.setPen(palette().color(QPalette::WindowText)); QFont f=p.font(); f.setItalic(true); p.setFont(f); p.drawText(rect(),Qt::AlignCenter,tr("No line data — pick a field & endpoints in the sidebar")); return; }
    // Left gutter fits the widest Y tick label (formatted below), so labels
    // hug the axis frame instead of floating in a fixed margin.
    QFont small=p.font(); small.setPointSize(small.pointSize()-1); p.setFont(small);
    QFontMetrics fm(small);
    float yLo,yHi; bool logEff;
    effectiveYRange(yLo,yHi,logEff);
    float t0, t1;
    effectiveTWindow(t0, t1);
    auto yFrac = [&](float val) -> float {
        if (logEff) {
            if (!(val > 0.0f) || !std::isfinite(val)) return std::numeric_limits<float>::quiet_NaN();
            return float((std::log10(val) - std::log10(yLo)) / (std::log10(yHi) - std::log10(yLo)));
        }
        return (val - yLo) / (yHi - yLo);
    };
    // Y ticks up front (nice linear steps, or decade log ticks): the left
    // gutter below fits the widest label.
    struct YTick { float frac; QString label; bool minor; };
    std::vector<YTick> yTicks;
    if (logEff) {
        const double llo = std::log10(yLo), lhi = std::log10(yHi);
        for (const auto& t : plotmath::logTicks(llo, lhi))
            yTicks.push_back({float((t.logV - llo) / (lhi - llo)), t.major ? logTickLabel(t.logV) : QString(), !t.major});
    } else {
        const auto yAxis = plotmath::linearAxisTicks(yLo, yHi, 5, 5);
        for (double v : yAxis.major)
            yTicks.push_back({float((v - yLo) / (yHi - yLo)), formatProbeValue(v, m_tickFormat), false});
        for (double v : yAxis.minor)
            yTicks.push_back({float((v - yLo) / (yHi - yLo)), QString(), true});
    }
    int yMaxW=0;
    for (const auto& t : yTicks)
        if (!t.label.isEmpty()) yMaxW=std::max(yMaxW, fm.horizontalAdvance(t.label));
    const int left = std::max(48, yMaxW + 34);   // 34px reserved for the rotated axis title column
    // Legend is an inside-frame overlay drawn after the curves (below);
    // only pinned + compare curves get entries \u2014 the title already names
    // the active line's field, placement and range.
    bool hasCompare = !m_cVals.empty() && m_cVals.size() == m_dists.size() && m_cLabel.size();
    m_rect=QRect(left,m_top,width()-left-m_right,height()-m_top-m_bottom);
    if(m_rect.width()<=0||m_rect.height()<=0) return;
    // Minor+major grid lines follow the Grid toggle (axis tick marks below
    // are always drawn).
    // Horizontal minors follow the Y ticks (full lines only up to 10 log
    // decades — beyond that they are axis tick marks only, below); vertical
    // minors subdivide each X major interval.
    if (m_gridVisible) {
        QColor minorGrid = palette().color(QPalette::WindowText);
        minorGrid.setAlpha(36);
        p.setPen(QPen(minorGrid, 1, Qt::SolidLine));
        const bool minorFullLines = !logEff || (std::log10(yHi) - std::log10(yLo)) <= 10.0;
        if (minorFullLines) {
            for (const auto& t : yTicks) {
                if (!t.minor) continue;
                int y = m_rect.bottom() - int(t.frac * m_rect.height());
                p.drawLine(m_rect.left(), y, m_rect.right(), y);
            }
        }
        for (int i = 0; i < 4; ++i) {
            for (int k = 1; k < 4; ++k) {
                const int x = m_rect.left() + (i * 4 + k) * m_rect.width() / 16;
                p.drawLine(x, m_rect.top(), x, m_rect.bottom());
            }
        }
    }
    if (m_gridVisible) {
        QColor grid = palette().color(QPalette::WindowText);
        grid.setAlpha(72);
        p.setPen(QPen(grid, 1, Qt::SolidLine));
        for (const auto& t : yTicks) {
            if (t.minor) continue;
            int y = m_rect.bottom() - int(t.frac * m_rect.height());
            p.drawLine(m_rect.left(), y, m_rect.right(), y);
        }
        for (int i = 1; i < 4; ++i) { int x = m_rect.left() + i * m_rect.width() / 4; p.drawLine(x, m_rect.top(), x, m_rect.bottom()); }
    }
    p.setPen(QPen(palette().color(QPalette::WindowText),1)); p.drawRect(m_rect);
    // curve builder: each series maps its own dists to the full plot width;
    // non-finite values break the path instead of bridging across the gap.
    auto makePath = [&](const std::vector<float>& dists, const std::vector<float>& vals) {
        QPainterPath path; bool pen=false;
        if (dists.size() < 2) return path;
        float lo = dists.front(), hi = dists.back();
        if (std::abs(hi - lo) < 1e-12f) hi = lo + 1;
        for (size_t i = 0; i < vals.size() && i < dists.size(); ++i) {
            float t = ((dists[i] - lo) / (hi - lo) - t0) / (t1 - t0);
            float v = yFrac(vals[i]);
            if (!std::isfinite(v) || !std::isfinite(t)) { pen=false; continue; }
            int x = m_rect.left() + int(t * m_rect.width());
            int y = m_rect.bottom() - int(v * m_rect.height());
            if (!pen) { path.moveTo(x, y); pen=true; } else path.lineTo(x, y);
        }
        return path;
    };
    // X positions for the hover dot need the same normalization per series.
    auto sampleX = [&](const std::vector<float>& dists, int idx) {
        float lo = dists.front(), hi = dists.back();
        if (std::abs(hi - lo) < 1e-12f) hi = lo + 1;
        float t = ((dists[idx] - lo) / (hi - lo) - t0) / (t1 - t0);
        return m_rect.left() + int(t * m_rect.width());
    };
    p.save(); p.setClipRect(m_rect);
    // pinned curves: oldest first, drawn UNDER the active line; hidden = skipped
    for (size_t s = 0; s < m_pinned.size(); ++s) {
        const auto& ps = m_pinned[s];
        if (ps.hidden || ps.dists.size() < 2) continue;
        p.setPen(QPen(QColor(kPinnedPalette[s % kMaxPinnedLines]), 2));
        p.drawPath(makePath(ps.dists, ps.vals));
    }
    // compare curve (other placement, same dists): dashed, drawn UNDER the primary
    if (hasCompare) {
        p.setPen(QPen(QColor(0xB0,0x54,0x3A), 2, Qt::DashLine));
        p.drawPath(makePath(m_dists, m_cVals));
    }
    p.setPen(QPen(QColor(0x4a,0x90,0xe2),2));
    p.drawPath(makePath(m_dists, m_vals));
    // hovered pinned line: redraw ON TOP, thicker — near-overlapping curves
    // (pins drawn under the active line) otherwise can't be told apart
    if (m_hoverLine >= 0 && m_hoverLine < (int)m_pinned.size() && !m_pinned[m_hoverLine].hidden &&
        m_pinned[m_hoverLine].dists.size() >= 2) {
        p.setPen(QPen(QColor(kPinnedPalette[m_hoverLine % kMaxPinnedLines]), 3));
        p.drawPath(makePath(m_pinned[m_hoverLine].dists, m_pinned[m_hoverLine].vals));
    }
    // hover dot: orange on the active line, series color on a pinned line
    {
        const std::vector<float>* hd = nullptr; const std::vector<float>* hv = nullptr; QColor hc(0xff,0x8c,0x00);
        if (m_hoverLine == -2) { hd=&m_dists; hv=&m_cVals; hc=QColor(0xB0,0x54,0x3A); }
        else if (m_hoverLine < 0) { hd=&m_dists; hv=&m_vals; }
        else if (m_hoverLine < (int)m_pinned.size()) { hd=&m_pinned[m_hoverLine].dists; hv=&m_pinned[m_hoverLine].vals; hc=QColor(kPinnedPalette[m_hoverLine % kMaxPinnedLines]); }
        if (hd && hv && m_hover >= 0 && m_hover < (int)hv->size() && m_hover < (int)hd->size() &&
            std::isfinite((*hv)[m_hover])) {
            const float v = yFrac((*hv)[m_hover]);
            if (std::isfinite(v)) {
                int x = sampleX(*hd, m_hover);
                int y = m_rect.bottom() - int(v * m_rect.height());
                p.setBrush(hc); p.setPen(Qt::NoPen); p.drawEllipse(QPoint(x,y),4,4);
            }
        }
    }
    p.restore();
    if (m_legendVisible) {
        std::vector<LegendEntry> entries;
        entries.reserve(m_pinned.size() + 1);
        for (size_t pi = 0; pi < m_pinned.size(); ++pi) {
            const auto& ps = m_pinned[pi];
            entries.push_back({ps.label, QColor(kPinnedPalette[pi % kMaxPinnedLines]), false, ps.hidden, int(pi)});
        }
        if (hasCompare)
            entries.push_back({m_cLabel, QColor(0xB0,0x54,0x3A), true, false, -1});
        m_legend.setEntries(std::move(entries));
        m_legend.layout(m_rect, fm);
        m_legend.draw(p, palette());
    }
    // axes
    p.setPen(palette().color(QPalette::WindowText));
    p.setFont(small);
    for (const auto& t : yTicks) {
        int y = m_rect.bottom() - int(t.frac * m_rect.height());
        if (t.minor) { p.drawLine(m_rect.left()-4, y, m_rect.left(), y); continue; }
        QString txt = t.label;
        int tickW = fm.horizontalAdvance(txt);
        int maxW = std::max(yMaxW, 1);
        if (tickW > maxW) { txt = fm.elidedText(txt, Qt::ElideRight, maxW); tickW = maxW; }
        // right-aligned, 6px off the frame so nothing floats in dead margin
        p.drawText(QRect(m_rect.left()-6-tickW, y-8, tickW, 16), Qt::AlignRight|Qt::AlignVCenter, txt);
    }
    float dMin=m_dists.front(), dMax=m_dists.back(); if(std::abs(dMax-dMin)<1e-12f) dMax=dMin+1;
    for(int i=0;i<=4;++i){
        float d=dMin + (dMax-dMin)*(t0 + (t1-t0)*(i/4.0f));
        int x=m_rect.left()+i*m_rect.width()/4;
        QString txt=formatProbeValue(d, m_tickFormat); txt=fm.elidedText(txt,Qt::ElideRight,58);
        QRect r; int fl=Qt::AlignTop;
        if(i==0){ r=QRect(x, m_rect.bottom()+2, 60, m_bottom-4); fl|=Qt::AlignLeft; if(r.right()>width()-2) r.moveRight(width()-2); }
        else if(i==4){ r=QRect(x-60,m_rect.bottom()+2,60,m_bottom-4); fl|=Qt::AlignRight; if(r.left()<m_rect.left()) r.moveLeft(m_rect.left()); if(r.right()>width()-2) r.moveRight(width()-2); }
        else { r=QRect(x-30,m_rect.bottom()+2,60,m_bottom-4); fl|=Qt::AlignHCenter; }
        p.drawText(r, fl, txt);
    }
    // title
    { QFont tf=p.font(); tf.setBold(true); p.setFont(tf);
      QString pl=m_placement==1?"Cell":"Vertex";
      QString title=QString("%1 [%2]  Line %3→%4").arg(m_field).arg(pl).arg(dMin,0,'g',4).arg(dMax,0,'g',4);
      if (hasCompare) title=QString("%1 [%2 vs %3]  Line %4→%5").arg(m_field).arg(pl).arg(m_cLabel).arg(dMin,0,'g',4).arg(dMax,0,'g',4);
      if (!m_pinned.empty()) title+=tr("  (+%1)").arg(m_pinned.size());
      if (logEff) title += tr("  (log scale)");
      else if (m_logY) title += tr("  (linear: non-positive data)");
      p.drawText(QRect(m_rect.left(),0,m_rect.width(),m_top), Qt::AlignCenter, title);
    }
    // X axis tick marks: majors at label positions, minors subdivided.
    p.setPen(palette().color(QPalette::WindowText));
    for (int i = 0; i <= 4; ++i) {
        const int x = m_rect.left() + i * m_rect.width() / 4;
        p.drawLine(x, m_rect.bottom(), x, m_rect.bottom() + 5);
    }
    {
        QColor tickCol = palette().color(QPalette::WindowText);
        tickCol.setAlpha(150);
        p.setPen(QPen(tickCol, 1));
        for (int i = 0; i < 4; ++i) {
            for (int k = 1; k < 4; ++k) {
                const int x = m_rect.left() + (i * 4 + k) * m_rect.width() / 16;
                p.drawLine(x, m_rect.bottom(), x, m_rect.bottom() + 3);
            }
        }
    }
    // axis titles: Y = field[placement], X = distance along the probe line
    { QFont tf=p.font(); tf.setItalic(false); p.setFont(tf);
      QString pl=m_placement==1?"Cell":"Vertex";
      p.save();
      p.translate(10, m_rect.top() + m_rect.height()/2.0);
      p.rotate(-90);
      p.drawText(QRect(-m_rect.height()/2, -7, m_rect.height(), 14), Qt::AlignCenter,
                 QString("%1 [%2]").arg(m_field).arg(pl));
      p.restore();
      p.drawText(QRect(m_rect.left(), m_rect.bottom()+2, m_rect.width(), m_bottom-2),
                 Qt::AlignHCenter|Qt::AlignBottom, tr("Distance along line"));
    }
}
void LinePlotWidget::mouseMoveEvent(QMouseEvent* e){
    if (m_legendPressActive) {
        if (!m_legendDragging && (e->pos() - m_legendPressPos).manhattanLength() > 3)
            m_legendDragging = true;
        if (m_legendDragging) {
            m_legend.dragBy(e->pos() - m_legendLastPos);
            m_legendLastPos = e->pos();
            setCursor(Qt::ClosedHandCursor);
            clearHover();
            update();
        }
        return;
    }
    if (m_panning) {
        const QPoint d = e->pos() - m_panStart;
        const float span = m_panT1 - m_panT0;
        if (m_rect.width() > 0 && span > 0) {
            double nt0 = m_panT0 - double(d.x()) * span / m_rect.width();
            double nt1 = nt0 + span;
            plotmath::clampView(nt0, nt1, 0.0, 1.0);
            m_t0 = float(nt0); m_t1 = float(nt1); m_hasTView = true;
            update();
        }
        return;
    }
    // Legend box: interactive rows give a hint tooltip & pointing hand.
    if (m_legendVisible && m_legend.contains(e->pos())) {
        const int idx = m_legend.entryIndexAt(e->pos());
        const int id = idx >= 0 ? m_legend.entries()[idx].id : -1;
        setCursor(id >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        if (id >= 0 && id < (int)m_pinned.size()) {
            const auto& ps = m_pinned[id];
            QToolTip::showText(e->globalPosition().toPoint(),
                tr("%1\nClick: hide/show \u2014 Right-click: remove").arg(ps.tipLabel.isEmpty()?ps.label:ps.tipLabel), this);
        } else if (idx >= 0 && m_legend.isElided(idx)) {
            QToolTip::showText(e->globalPosition().toPoint(),
                               QString("<qt><p style=\"width:300px\">%1</p></qt>").arg(m_legend.entries()[idx].label.toHtmlEscaped()), this);
        } else {
            QToolTip::hideText();
        }
        clearHover(); update();
        return;
    }
    if (cursor().shape() != Qt::ArrowCursor) setCursor(Qt::ArrowCursor);
    bool anyData = !m_dists.empty() || !m_pinned.empty();
    if(!anyData || m_rect.width()<=0){ clearHover(); update(); return; }
    QPoint pos=e->pos();
    if(!m_rect.contains(pos)){ clearHover(); update(); return; }
    // Every series spans the full plot width, so the mouse x maps to a param
    // fraction t that ALL lines share \u2014 x alone can't tell lines apart. The
    // hovered line is therefore the curve whose VALUE at t is vertically
    // nearest the cursor; the readout then lists every visible line's value.
    float vt0, vt1;
    effectiveTWindow(vt0, vt1);
    const float fx = float(pos.x()-m_rect.left())/float(m_rect.width());
    float t = vt0 + fx * (vt1 - vt0);
    float yLo,yHi; bool logEff;
    effectiveYRange(yLo,yHi,logEff);
    auto yFrac = [&](float val) -> float {
        if (logEff) {
            if (!(val > 0.0f) || !std::isfinite(val)) return std::numeric_limits<float>::quiet_NaN();
            return float((std::log10(val) - std::log10(yLo)) / (std::log10(yHi) - std::log10(yLo)));
        }
        return (val - yLo) / (yHi - yLo);
    };
    auto nearest = [](const std::vector<float>& dists, float tt) {
        if (dists.size() < 2) return -1;
        float lo = dists.front(), hi = dists.back();
        if (std::abs(hi - lo) < 1e-12f) hi = lo + 1;
        int best=-1; float bestD=1e30f;
        for (size_t i = 0; i < dists.size(); ++i) {
            float dd = std::abs((dists[i]-lo)/(hi-lo) - tt);
            if (dd < bestD) { bestD=dd; best=int(i); }
        }
        return best;
    };
    struct Row { int line; int idx; QString label; QString tip; };
    std::vector<Row> rows;
    float bestY=1e30f; int hoverRow=-1;
    auto consider = [&](int line, const std::vector<float>& d, const std::vector<float>& v,
                        const QString& label, const QString& tip) {
        // Note: dists/vals lengths always match by construction (same N per line,
        // guaranteed by PlotWindow::sampleLine).
        int idx = nearest(d, t);
        if (idx < 0 || idx >= (int)d.size() || idx >= (int)v.size()) return;
        float val = v[idx];
        if (!std::isfinite(val)) return; // no finite value here \u2192 not hoverable
        const float yf = yFrac(val);
        if (!std::isfinite(yf)) return;
        float yPix = float(m_rect.bottom()) - yf * float(m_rect.height());
        float dy = std::abs(float(pos.y()) - yPix);
        if (dy < bestY) { bestY = dy; hoverRow = int(rows.size()); }
        rows.push_back({ line, idx, label, tip });
    };
    QString activeLabel = tr("%1 [%2]").arg(m_field).arg(m_placement==1?tr("Cell"):tr("Vertex"));
    if (!m_dists.empty())
        consider(-1, m_dists, m_vals, activeLabel, activeLabel);
    const bool hasCompare = !m_cVals.empty() && m_cVals.size() == m_dists.size() && !m_cLabel.isEmpty();
    if (hasCompare)
        consider(-2, m_dists, m_cVals, m_cLabel, m_cLabel);
    for (size_t s2 = 0; s2 < m_pinned.size(); ++s2) {
        if (m_pinned[s2].hidden) continue;
        consider(int(s2), m_pinned[s2].dists, m_pinned[s2].vals, m_pinned[s2].label,
                 m_pinned[s2].tipLabel.isEmpty() ? m_pinned[s2].label : m_pinned[s2].tipLabel);
    }
    // Tooltip only when the cursor is actually ON (or within a few px of) a
    // curve \u2014 free plot space shows no tooltip so stray hovers don't trigger.
    constexpr float kHoverPx = 12.0f;
    if (hoverRow < 0 || bestY > kHoverPx) {
        clearHover(); update();
        return;
    }
    if (rows[hoverRow].line != m_hoverLine || rows[hoverRow].idx != m_hover) {
        m_hoverLine = rows[hoverRow].line; m_hover = rows[hoverRow].idx;
        update();
    }
    const Row& hr = rows[hoverRow];
    const auto& hd2 = hr.line == -2 ? m_dists : (hr.line < 0 ? m_dists : m_pinned[hr.line].dists);
    const auto& hv2 = hr.line == -2 ? m_cVals : (hr.line < 0 ? m_vals : m_pinned[hr.line].vals);
    QString tip = tr("%1\nX: %2\nY: %3").arg(hr.tip.isEmpty()?hr.label:hr.tip)
                                      .arg(hd2[hr.idx],0,'g',4).arg(hv2[hr.idx],0,'g',4);
    QToolTip::showText(e->globalPosition().toPoint(), tip, this);
}
void LinePlotWidget::mousePressEvent(QMouseEvent* e){
    if (m_legendVisible && m_legend.contains(e->pos())) {
        const int idx = m_legend.entryIndexAt(e->pos());
        const int id = idx >= 0 ? m_legend.entries()[idx].id : -1;
        if (e->button() == Qt::RightButton && id >= 0) {
            emit pinnedRemoveRequested(id);
            return;
        }
        if (e->button() == Qt::LeftButton) {
            m_legendPressActive = true;
            m_legendDragging = false;
            m_legendPressPos = e->pos();
            m_legendLastPos = e->pos();
            m_legendPressEntry = idx;
            e->accept();
        }
        return;
    }
    if (e->button() == Qt::LeftButton && m_rect.width() > 0 && !m_dists.empty()) {
        m_panning = true;
        m_panStart = e->pos();
        m_panT0 = m_hasTView ? m_t0 : 0.0f;
        m_panT1 = m_hasTView ? m_t1 : 1.0f;
        clearHover();
        setCursor(Qt::ClosedHandCursor);
    }
}
void LinePlotWidget::mouseReleaseEvent(QMouseEvent* e){
    if (m_legendPressActive && e->button() == Qt::LeftButton) {
        const bool wasDrag = m_legendDragging;
        const int pressEntry = m_legendPressEntry;
        m_legendPressActive = false;
        m_legendDragging = false;
        setCursor(Qt::ArrowCursor);
        if (!wasDrag && pressEntry >= 0 && pressEntry < (int)m_legend.entries().size()
            && m_legend.entryIndexAt(e->pos()) == pressEntry) {
            const int id = m_legend.entries()[pressEntry].id;
            if (id >= 0) emit pinnedVisibilityToggled(id);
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
void LinePlotWidget::mouseDoubleClickEvent(QMouseEvent* e){
    if (e->button() == Qt::LeftButton) resetView();
    QWidget::mouseDoubleClickEvent(e);
}
void LinePlotWidget::wheelEvent(QWheelEvent* e){
    if (m_dists.empty() || m_rect.width() <= 0 || !m_rect.contains(e->position().toPoint())) return;
    if (m_legendVisible && m_legend.contains(e->position().toPoint())) {
        m_legend.scrollBy(e->angleDelta().y() > 0 ? -3 : 3);
        update();
        e->accept();
        return;
    }
    const float fx = std::clamp(float(e->position().x() - m_rect.left()) / m_rect.width(), 0.0f, 1.0f);
    float ct0, ct1;
    effectiveTWindow(ct0, ct1);
    const float cursorT = ct0 + fx * (ct1 - ct0);
    const float factor = e->angleDelta().y() > 0 ? 0.8f : 1.25f;
    double nt0 = cursorT + (ct0 - cursorT) * factor;
    double nt1 = cursorT + (ct1 - cursorT) * factor;
    if (nt1 - nt0 < 1e-4) { nt0 = cursorT - 5e-5; nt1 = cursorT + 5e-5; }
    plotmath::clampView(nt0, nt1, 0.0, 1.0);
    m_t0 = float(nt0); m_t1 = float(nt1); m_hasTView = true;
    clearHover();
    update();
    e->accept();
}
void LinePlotWidget::keyPressEvent(QKeyEvent* e){
    auto step = [&](int dir) {
        const std::vector<float>* vals = nullptr;
        if (m_hoverLine == -2) vals = &m_cVals;
        else if (m_hoverLine < 0) vals = &m_vals;
        else if (m_hoverLine < (int)m_pinned.size()) vals = &m_pinned[m_hoverLine].vals;
        if (!vals || vals->empty()) return;
        m_hover = std::clamp(m_hover + dir, 0, (int)vals->size() - 1);
        update();
    };
    switch (e->key()) {
    case Qt::Key_Escape: resetView(); e->accept(); return;
    case Qt::Key_Left: case Qt::Key_Up: step(-1); e->accept(); return;
    case Qt::Key_Right: case Qt::Key_Down: step(+1); e->accept(); return;
    default: break;
    }
    QWidget::keyPressEvent(e);
}
void LinePlotWidget::leaveEvent(QEvent* e){ m_legendPressActive = false; m_legendDragging = false; clearHover(); update(); QWidget::leaveEvent(e); }
