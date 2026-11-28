#include "metricsclient.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QTimer>

#include <cmath>

namespace
{
const QString kPrefix = QStringLiteral("org.deepfilter.DeepFilterLadspa.Instance.");
const QString kPath = QStringLiteral("/org/deepfilter/DeepFilterLadspa/Instance");
const QString kIface = QStringLiteral("org.deepfilter.DeepFilterLadspa.Instance");
constexpr quint32 kLeaseSecs = 5;
} // namespace

int DfMetrics::dominantStage() const
{
    int best = Silence;
    for (int i = 0; i < stages.size(); ++i) {
        if (stages[i] > stages.value(best)) {
            best = i;
        }
    }
    return best;
}

bool DfMetrics::speech() const
{
    // The stages only say what was processed (with low thresholds plain noise is processed
    // too); the model's SNR estimate tells speech from noise.
    return !std::isnan(lsnr) && lsnr > kSpeechSnrDb;
}

MetricsClient::MetricsClient(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setInterval(2000);
    connect(m_timer, &QTimer::timeout, this, &MetricsClient::tick);
    // All instances share path and interface; the sender tells them apart.
    QDBusConnection::sessionBus().connect(QString(), kPath, kIface, QStringLiteral("Metrics"), this, SLOT(onMetrics(QDBusMessage)));
}

void MetricsClient::setActive(bool active)
{
    if (active == m_active) {
        return;
    }
    m_active = active;
    if (active) {
        tick();
        m_timer->start();
    } else {
        m_timer->stop(); // the plugins stop collecting when the lease runs out (5 s)
    }
}

const DfInstance *MetricsClient::instanceFor(quint32 pid, int channels) const
{
    const DfInstance *fallback = nullptr;
    for (const DfInstance &i : m_instances) {
        if (i.pid != pid) {
            continue;
        }
        if (channels <= 0 || i.channels == channels) {
            return &i;
        }
        fallback = &i;
    }
    return fallback;
}

void MetricsClient::tick()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    auto *watcher = new QDBusPendingCallWatcher(bus.interface()->asyncCall(QStringLiteral("ListNames")), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QStringList> reply = *w;
        if (reply.isError()) {
            return;
        }
        QDBusConnection bus = QDBusConnection::sessionBus();
        const QStringList names = reply.value();
        bool changed = false;
        for (auto it = m_instances.begin(); it != m_instances.end();) {
            if (!names.contains(it.key())) {
                it = m_instances.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        for (const QString &name : names) {
            if (!name.startsWith(kPrefix)) {
                continue;
            }
            // Renew the lease (fire and forget).
            QDBusMessage watch = QDBusMessage::createMethodCall(name, kPath, kIface, QStringLiteral("Watch"));
            watch << kLeaseSecs;
            bus.asyncCall(watch);
            if (m_instances.contains(name)) {
                continue;
            }
            // New instance: its unique name and properties.
            DfInstance inst;
            inst.service = name;
            inst.owner = bus.interface()->serviceOwner(name).value();
            QDBusMessage get = QDBusMessage::createMethodCall(name, kPath, QStringLiteral("org.freedesktop.DBus.Properties"),
                                                              QStringLiteral("GetAll"));
            get << kIface;
            const QDBusMessage props = bus.call(get, QDBus::Block, 1000);
            if (props.type() != QDBusMessage::ReplyMessage || props.arguments().isEmpty()) {
                continue;
            }
            const QVariantMap map = qdbus_cast<QVariantMap>(props.arguments().constFirst());
            inst.pid = map.value(QStringLiteral("Pid")).toUInt();
            inst.channels = map.value(QStringLiteral("Channels")).toInt();
            inst.model = map.value(QStringLiteral("Model")).toString();
            m_instances.insert(name, inst);
            changed = true;
        }
        if (changed) {
            Q_EMIT instancesChanged();
        }
    });
}

void MetricsClient::onMetrics(const QDBusMessage &msg)
{
    const QList<QVariant> a = msg.arguments();
    if (a.size() < 11) {
        return;
    }
    const DfInstance *inst = nullptr;
    for (const DfInstance &i : std::as_const(m_instances)) {
        if (i.owner == msg.service()) {
            inst = &i;
        }
    }
    if (!inst) {
        return; // not (yet) known: picked up by the next tick
    }
    DfMetrics m;
    m.frames = a[0].toUInt();
    m.stages = qdbus_cast<QList<quint32>>(a[1]);
    m.lsnr = a[2].toDouble();
    m.inPeak = a[3].toDouble();
    m.inRms = a[4].toDouble();
    m.outPeak = a[5].toDouble();
    m.outRms = a[6].toDouble();
    m.procAvg = a[7].toDouble();
    m.procMax = a[8].toDouble();
    m.underruns = a[9].toUInt();
    m.dropped = a[10].toUInt();
    Q_EMIT metrics(*inst, m);
}
