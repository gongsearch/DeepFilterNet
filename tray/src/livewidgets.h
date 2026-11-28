// Small widgets for the live view.
#pragma once

#include <QList>
#include <QSlider>
#include <QWidget>

// Horizontal level meter: RMS as a bar, peak as a line, -60..0 dBFS.
class LevelMeter : public QWidget
{
    Q_OBJECT
public:
    explicit LevelMeter(QWidget *parent = nullptr);
    void setLevels(double rmsDb, double peakDb); // NaN: no data
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    double m_rms = qQNaN();
    double m_peak = qQNaN();
    double m_hold = -120; // peak hold, falls slowly
};

// Share of the processing stages in the last summary, as a segmented bar.
class StageBar : public QWidget
{
    Q_OBJECT
public:
    explicit StageBar(QWidget *parent = nullptr);
    void setCounts(const QList<quint32> &counts); // empty: no data
    static QColor stageColor(int stage);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QList<quint32> m_counts;
};

// Slider that also shows a marker (the current estimated SNR) on its scale.
class MarkerSlider : public QSlider
{
    Q_OBJECT
public:
    using QSlider::QSlider;
    void setMarker(double sliderValue); // in slider units; NaN hides it

protected:
    void paintEvent(QPaintEvent *e) override;

private:
    double m_marker = qQNaN();
};
