#pragma once
#include <QWidget>
#include <QVector>
#include <cstdint>
#include <vector>

class PlotWidget : public QWidget {
    Q_OBJECT
public:
    explicit PlotWidget(QWidget* parent = nullptr);

    void setHistogram(const std::vector<uint32_t>& bins, float dataMin, float dataMax,
                      const QString& fieldName, size_t numValues);
    void setTickFormat(int fmt) { m_tickFormat = (fmt >= 0 && fmt <= 2) ? fmt : 1; }
    void clear();
    // Display parity with the other canvases: x-domain zoom/pan survives
    // setHistogram refreshes (clamped into the new domain).
    void setGridVisible(bool on) { m_gridVisible = on; update(); }
    bool gridVisible() const { return m_gridVisible; }
    void resetView();


protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    std::vector<uint32_t> m_bins;
    float m_dataMin = 0.0f, m_dataMax = 1.0f;
    QString m_fieldName;
    size_t m_numValues = 0;
    uint32_t m_maxBin = 0;
    int m_hoverBin = -1;
    int m_tickFormat = 1;

    bool m_gridVisible = true;
    bool m_hasXView = false;
    float m_x0 = 0.0f, m_x1 = 1.0f;
    bool m_panning = false;
    QPoint m_panStart;
    float m_panX0 = 0.0f, m_panX1 = 1.0f;


    QRect m_plotRect; // computed in paintEvent
    int m_leftPad = 56, m_rightPad = 12, m_topPad = 16, m_bottomPad = 28;
};
