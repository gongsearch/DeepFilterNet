// Live metrics of the DeepFilter plugin instances over D-Bus (plugin 0.5.7-3+, feature "dbus").
// Each instance owns `org.deepfilter.DeepFilterLadspa.Instance.I<pid>_<id>`; the plugin only
// collects metrics while a client keeps renewing its `Watch` lease, which this class does while
// it is active.
#pragma once

#include <QDBusMessage>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>

class QTimer;

struct DfMetrics {
    // Frames per stage in this 100 ms summary, in the plugin's order.
    enum Stage { Silence = 0, Bypass, NoiseOnly, Clean, Erb, ErbDf, StageCount };
    quint32 frames = 0;
    QList<quint32> stages;
    double lsnr = 0;  // mean estimated SNR (dB), NaN if the network did not run
    double inPeak = -120, inRms = -120, outPeak = -120, outRms = -120; // dBFS
    double procAvg = 0, procMax = 0; // ms per 10 ms frame
    quint32 underruns = 0, dropped = 0;

    int dominantStage() const;
    // Speech: the mean estimated SNR of the summary is above kSpeechSnrDb.
    static constexpr double kSpeechSnrDb = 3.;
    bool speech() const;
};

struct DfInstance {
    QString service; // well-known name
    QString owner;   // unique name, the sender of its signals
    quint32 pid = 0;
    int channels = 0;
    QString model;
};

class MetricsClient : public QObject
{
    Q_OBJECT
public:
    explicit MetricsClient(QObject *parent = nullptr);

    // Watch the instances (renew the lease every 2 s) or let the leases run out.
    void setActive(bool active);
    bool isActive() const { return m_active; }

    // The instance belonging to a filter: same process, and the same channel count if known.
    const DfInstance *instanceFor(quint32 pid, int channels) const;

Q_SIGNALS:
    void metrics(const DfInstance &instance, const DfMetrics &m);
    void instancesChanged();

private Q_SLOTS:
    void onMetrics(const QDBusMessage &msg);

private:
    void tick();

    bool m_active = false;
    QTimer *m_timer;
    QHash<QString, DfInstance> m_instances; // by well-known name
};
