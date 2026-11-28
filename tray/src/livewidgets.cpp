#include "livewidgets.h"

#include <QPainter>
#include <QStyle>
#include <QStyleOptionSlider>

#include <cmath>

namespace
{
constexpr double kMinDb = -60.;

double frac(double db)
{
    return std::clamp((db - kMinDb) / -kMinDb, 0., 1.);
}
} // namespace

LevelMeter::LevelMeter(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(12);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize LevelMeter::sizeHint() const
{
    return {220, 14};
}

void LevelMeter::setLevels(double rmsDb, double peakDb)
{
    m_rms = rmsDb;
    m_peak = peakDb;
    if (std::isnan(peakDb)) {
        m_hold = -120;
    } else {
        m_hold = std::max(peakDb, m_hold - 1.5); // ~15 dB/s at 10 updates per second
    }
    update();
}

void LevelMeter::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QPalette pal = palette();
    p.setPen(pal.color(QPalette::Mid));
    p.setBrush(pal.color(QPalette::Base));
    p.drawRoundedRect(r, 3, 3);
    if (std::isnan(m_rms)) {
        return;
    }
    const QRectF inner = r.adjusted(2, 2, -2, -2);
    // RMS bar: green, yellow above -18 dBFS, red above -6 dBFS.
    QLinearGradient g(inner.topLeft(), inner.topRight());
    g.setColorAt(0, QColor(0x27, 0xae, 0x60));
    g.setColorAt(frac(-18), QColor(0x27, 0xae, 0x60));
    g.setColorAt(frac(-12), QColor(0xf6, 0x74, 0x00));
    g.setColorAt(frac(-6), QColor(0xda, 0x44, 0x53));
    g.setColorAt(1, QColor(0xda, 0x44, 0x53));
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawRect(QRectF(inner.left(), inner.top(), inner.width() * frac(m_rms), inner.height()));
    // Peak hold line
    const double x = inner.left() + inner.width() * frac(m_hold);
    p.setPen(QPen(pal.color(QPalette::Text), 2));
    p.drawLine(QPointF(x, inner.top()), QPointF(x, inner.bottom()));
    // Scale ticks every 10 dB
    p.setPen(QPen(pal.color(QPalette::Mid), 1));
    for (int db = -50; db < 0; db += 10) {
        const double tx = inner.left() + inner.width() * frac(db);
        p.drawLine(QPointF(tx, inner.bottom() - 3), QPointF(tx, inner.bottom()));
    }
}

StageBar::StageBar(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(12);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize StageBar::sizeHint() const
{
    return {220, 14};
}

QColor StageBar::stageColor(int stage)
{
    switch (stage) {
    case 0: // silence
        return QColor(0x7f, 0x8c, 0x8d);
    case 1: // bypass
        return QColor(0x95, 0xa5, 0xa6);
    case 2: // noise only (muted)
        return QColor(0xda, 0x44, 0x53);
    case 3: // clean speech (passed)
        return QColor(0x3d, 0xae, 0xe9);
    case 4: // ERB only
        return QColor(0x1d, 0x99, 0xf3).darker(115);
    default: // ERB + deep filter
        return QColor(0x27, 0xae, 0x60);
    }
}

void StageBar::setCounts(const QList<quint32> &counts)
{
    m_counts = counts;
    update();
}

void StageBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(palette().color(QPalette::Mid));
    p.setBrush(palette().color(QPalette::Base));
    p.drawRoundedRect(r, 3, 3);
    quint32 total = 0;
    for (quint32 c : std::as_const(m_counts)) {
        total += c;
    }
    if (total == 0) {
        return;
    }
    const QRectF inner = r.adjusted(2, 2, -2, -2);
    double x = inner.left();
    p.setPen(Qt::NoPen);
    for (int i = 0; i < m_counts.size(); ++i) {
        const double w = inner.width() * m_counts[i] / total;
        p.setBrush(stageColor(i));
        p.drawRect(QRectF(x, inner.top(), w, inner.height()));
        x += w;
    }
}

void MarkerSlider::setMarker(double sliderValue)
{
    if (std::isnan(sliderValue) && std::isnan(m_marker)) {
        return;
    }
    m_marker = sliderValue;
    update();
}

void MarkerSlider::paintEvent(QPaintEvent *e)
{
    QSlider::paintEvent(e);
    if (std::isnan(m_marker)) {
        return;
    }
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const int span = groove.width() - handle.width();
    const double v = std::clamp(m_marker, double(minimum()), double(maximum()));
    const double x = groove.left() + handle.width() / 2.0 + span * (v - minimum()) / std::max(1, maximum() - minimum());
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0xf6, 0x74, 0x00));
    // Small triangle under the groove pointing up at the current SNR.
    const double y = groove.bottom() + 1;
    const QPointF tri[3] = {{x, y}, {x - 5, y + 7}, {x + 5, y + 7}};
    p.drawPolygon(tri, 3);
}
