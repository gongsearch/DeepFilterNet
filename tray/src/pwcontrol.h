// PipeWire side: finds filter-chain nodes that contain the DeepFilter plugin and reads / sets
// its controls through the node's Props "params" (the same mechanism as
// `pw-cli set-param <node> Props '{ params = [ "<name>:<port>" <value> ] }'`).
#pragma once

#include <QHash>
#include <QMap>
#include <QObject>
#include <QString>

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_registry;

struct DfChain {
    quint32 nodeId = 0;  // PipeWire node that carries the filter graph controls
    QString prefix;      // filter graph node name of the DeepFilter plugin, e.g. "DeepFilter_Mono"
    QString nodeName;    // node.name, stable across restarts (used for saved settings)
    QString description; // node.description or node.name
    QString configName;  // config.name of the process that owns the node (e.g. filter-chain.conf)
    quint32 pid = 0;     // process that runs the filter chain (matches the plugin's D-Bus Pid)
    int channels = 0;    // audio.channels of the node, 0 if unknown
    QMap<QString, double> values; // port name -> current value

    QString key() const { return nodeName + QLatin1Char('/') + prefix; }
};

class PwControl : public QObject
{
    Q_OBJECT
public:
    explicit PwControl(QObject *parent = nullptr);
    ~PwControl() override;

    // Connects to PipeWire; on failure (or a later disconnect) it retries every few seconds.
    void start();

    // Sets controls of one DeepFilter instance: port name -> value.
    void setControls(quint32 nodeId, const QString &prefix, const QMap<QString, double> &values);

    bool connected() const { return m_core != nullptr; }

Q_SIGNALS:
    void chainChanged(const DfChain &chain); // new instance or changed values
    void chainRemoved(quint32 nodeId, const QString &prefix);
    void connectionChanged(bool connected);

private:
    struct Node;
    friend struct PwCallbacks;

    bool connectNow();
    void disconnectNow();
    void scheduleReconnect();

    // Called on the PipeWire thread, forwarded to the Qt thread.
    void nodeParams(Node *node, const QHash<QString, QMap<QString, double>> &byPrefix);
    void nodeGone(Node *node);

    pw_thread_loop *m_loop = nullptr;
    pw_context *m_context = nullptr;
    pw_core *m_core = nullptr;
    pw_registry *m_registry = nullptr;
    void *m_coreHook = nullptr;     // spa_hook
    void *m_registryHook = nullptr; // spa_hook
    QHash<quint32, Node *> m_nodes; // only touched with the loop locked / on the PipeWire thread
    struct Client;
    QHash<quint32, Client *> m_clients; // client id -> config.name (PipeWire thread)
    bool m_reconnectPending = false;
};
