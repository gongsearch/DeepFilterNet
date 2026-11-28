#include "pwcontrol.h"

#include "controls.h"

#include <QDebug>
#include <QMetaObject>
#include <QTimer>

#include <cerrno>
#include <cstring>

#include <pipewire/pipewire.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/utils/result.h>

struct PwControl::Node {
    PwControl *self = nullptr;
    quint32 id = 0;
    pw_proxy *proxy = nullptr;
    spa_hook nodeListener{};
    spa_hook proxyListener{};
    QString name;
    QString description;
    quint32 clientId = SPA_ID_INVALID;
    int channels = 0;
    bool subscribed = false;
    QHash<QString, QMap<QString, double>> chains; // prefix -> values (last seen)
};

struct PwControl::Client {
    quint32 id = 0;
    pw_proxy *proxy = nullptr;
    spa_hook clientListener{};
    spa_hook proxyListener{};
    QString configName;
    quint32 pid = 0;
};

namespace
{
QString propString(const spa_dict *props, const char *key)
{
    const char *v = props ? spa_dict_lookup(props, key) : nullptr;
    return v ? QString::fromUtf8(v) : QString();
}

bool podNumber(const spa_pod *pod, double *out)
{
    float f;
    double d;
    int32_t i;
    int64_t l;
    bool b;
    if (spa_pod_get_float(pod, &f) == 0) {
        *out = f;
    } else if (spa_pod_get_double(pod, &d) == 0) {
        *out = d;
    } else if (spa_pod_get_int(pod, &i) == 0) {
        *out = i;
    } else if (spa_pod_get_long(pod, &l) == 0) {
        *out = double(l);
    } else if (spa_pod_get_bool(pod, &b) == 0) {
        *out = b ? 1. : 0.;
    } else {
        return false;
    }
    return true;
}

// Extracts "<prefix>:<port>" = value pairs of DeepFilter ports from a Props object.
QHash<QString, QMap<QString, double>> parseProps(const spa_pod *param)
{
    QHash<QString, QMap<QString, double>> result;
    if (!param || !spa_pod_is_object_type(param, SPA_TYPE_OBJECT_Props)) {
        return result;
    }
    const spa_pod_prop *prop = spa_pod_find_prop(param, nullptr, SPA_PROP_params);
    if (!prop || !spa_pod_is_struct(&prop->value)) {
        return result;
    }
    const spa_pod *key = nullptr;
    const auto *st = reinterpret_cast<const spa_pod_struct *>(&prop->value);
    const spa_pod *p;
    SPA_POD_STRUCT_FOREACH(st, p)
    {
        if (!key) {
            key = p;
            continue;
        }
        const char *k = nullptr;
        double value;
        if (spa_pod_get_string(key, &k) == 0 && k && podNumber(p, &value)) {
            const QString full = QString::fromUtf8(k);
            const int colon = full.lastIndexOf(QLatin1Char(':'));
            if (colon > 0) {
                const QString port = full.mid(colon + 1);
                if (findControl(port)) {
                    result[full.left(colon)].insert(port, value);
                }
            }
        }
        key = nullptr;
    }
    // Only a complete set of ports is a DeepFilter instance (another plugin could share a name).
    for (auto it = result.begin(); it != result.end();) {
        if (!it->contains(kAttenLimPort)) {
            it = result.erase(it);
        } else {
            ++it;
        }
    }
    return result;
}
} // namespace

struct PwCallbacks {
    static void nodeInfo(void *data, const pw_node_info *info)
    {
        auto *n = static_cast<PwControl::Node *>(data);
        if (info->change_mask & PW_NODE_CHANGE_MASK_PROPS) {
            n->name = propString(info->props, PW_KEY_NODE_NAME);
            n->description = propString(info->props, PW_KEY_NODE_DESCRIPTION);
            if (n->description.isEmpty()) {
                n->description = n->name;
            }
            n->channels = propString(info->props, PW_KEY_AUDIO_CHANNELS).toInt();
            bool ok = false;
            const quint32 cid = propString(info->props, PW_KEY_CLIENT_ID).toUInt(&ok);
            if (ok) {
                n->clientId = cid;
            }
        }
        if (!n->subscribed && (info->change_mask & PW_NODE_CHANGE_MASK_PARAMS)) {
            for (uint32_t i = 0; i < info->n_params; ++i) {
                if (info->params[i].id == SPA_PARAM_Props) {
                    uint32_t ids[] = {SPA_PARAM_Props};
                    pw_node_subscribe_params(reinterpret_cast<pw_node *>(n->proxy), ids, 1);
                    n->subscribed = true;
                    break;
                }
            }
        }
    }

    static void nodeParam(void *data, int, uint32_t id, uint32_t, uint32_t, const spa_pod *param)
    {
        auto *n = static_cast<PwControl::Node *>(data);
        if (id != SPA_PARAM_Props) {
            return;
        }
        const auto chains = parseProps(param);
        if (!chains.isEmpty()) {
            n->self->nodeParams(n, chains);
        }
    }

    static void proxyRemoved(void *data)
    {
        auto *n = static_cast<PwControl::Node *>(data);
        pw_proxy_destroy(n->proxy);
    }

    static void proxyDestroy(void *data)
    {
        auto *n = static_cast<PwControl::Node *>(data);
        spa_hook_remove(&n->nodeListener);
        spa_hook_remove(&n->proxyListener);
        n->proxy = nullptr;
    }

    static void clientInfo(void *data, const pw_client_info *info)
    {
        auto *c = static_cast<PwControl::Client *>(data);
        if (info->change_mask & PW_CLIENT_CHANGE_MASK_PROPS) {
            c->configName = propString(info->props, "config.name");
            c->pid = propString(info->props, PW_KEY_APP_PROCESS_ID).toUInt();
            if (c->pid == 0) {
                c->pid = propString(info->props, PW_KEY_SEC_PID).toUInt();
            }
        }
    }

    static void clientProxyRemoved(void *data)
    {
        auto *c = static_cast<PwControl::Client *>(data);
        pw_proxy_destroy(c->proxy);
    }

    static void clientProxyDestroy(void *data)
    {
        auto *c = static_cast<PwControl::Client *>(data);
        spa_hook_remove(&c->clientListener);
        spa_hook_remove(&c->proxyListener);
        c->proxy = nullptr;
    }

    static void bindClient(PwControl *self, uint32_t id, const char *type)
    {
        auto *proxy = static_cast<pw_proxy *>(pw_registry_bind(self->m_registry, id, type, PW_VERSION_CLIENT, 0));
        if (!proxy) {
            return;
        }
        auto *c = new PwControl::Client;
        c->id = id;
        c->proxy = proxy;
        static const pw_client_events clientEvents = [] {
            pw_client_events e{};
            e.version = PW_VERSION_CLIENT_EVENTS;
            e.info = clientInfo;
            return e;
        }();
        static const pw_proxy_events proxyEvents = [] {
            pw_proxy_events e{};
            e.version = PW_VERSION_PROXY_EVENTS;
            e.destroy = clientProxyDestroy;
            e.removed = clientProxyRemoved;
            return e;
        }();
        pw_client_add_listener(reinterpret_cast<pw_client *>(proxy), &c->clientListener, &clientEvents, c);
        pw_proxy_add_listener(proxy, &c->proxyListener, &proxyEvents, c);
        self->m_clients.insert(id, c);
    }

    static void registryGlobal(void *data, uint32_t id, uint32_t, const char *type, uint32_t, const spa_dict *)
    {
        auto *self = static_cast<PwControl *>(data);
        if (std::strcmp(type, PW_TYPE_INTERFACE_Client) == 0) {
            bindClient(self, id, type);
            return;
        }
        if (std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0) {
            return;
        }
        auto *proxy = static_cast<pw_proxy *>(pw_registry_bind(self->m_registry, id, type, PW_VERSION_NODE, 0));
        if (!proxy) {
            return;
        }
        auto *n = new PwControl::Node;
        n->self = self;
        n->id = id;
        n->proxy = proxy;
        static const pw_node_events nodeEvents = [] {
            pw_node_events e{};
            e.version = PW_VERSION_NODE_EVENTS;
            e.info = nodeInfo;
            e.param = nodeParam;
            return e;
        }();
        static const pw_proxy_events proxyEvents = [] {
            pw_proxy_events e{};
            e.version = PW_VERSION_PROXY_EVENTS;
            e.destroy = proxyDestroy;
            e.removed = proxyRemoved;
            return e;
        }();
        pw_node_add_listener(reinterpret_cast<pw_node *>(proxy), &n->nodeListener, &nodeEvents, n);
        pw_proxy_add_listener(proxy, &n->proxyListener, &proxyEvents, n);
        self->m_nodes.insert(id, n);
    }

    static void registryGlobalRemove(void *data, uint32_t id)
    {
        auto *self = static_cast<PwControl *>(data);
        if (PwControl::Client *c = self->m_clients.take(id)) {
            if (c->proxy) {
                pw_proxy_destroy(c->proxy);
            }
            delete c;
            return;
        }
        PwControl::Node *n = self->m_nodes.take(id);
        if (!n) {
            return;
        }
        self->nodeGone(n);
        if (n->proxy) {
            pw_proxy_destroy(n->proxy);
        }
        delete n;
    }

    static void coreError(void *data, uint32_t id, int, int res, const char *message)
    {
        auto *self = static_cast<PwControl *>(data);
        qWarning("PipeWire error on %u: %s (%s)", id, message, spa_strerror(res));
        if (id == PW_ID_CORE && res == -EPIPE) {
            QMetaObject::invokeMethod(
                self,
                [self] {
                    self->disconnectNow();
                    self->scheduleReconnect();
                },
                Qt::QueuedConnection);
        }
    }
};

PwControl::PwControl(QObject *parent)
    : QObject(parent)
{
    pw_init(nullptr, nullptr);
}

PwControl::~PwControl()
{
    disconnectNow();
    pw_deinit();
}

void PwControl::start()
{
    if (!connectNow()) {
        scheduleReconnect();
    }
}

void PwControl::scheduleReconnect()
{
    if (m_reconnectPending) {
        return;
    }
    m_reconnectPending = true;
    QTimer::singleShot(3000, this, [this] {
        m_reconnectPending = false;
        if (!m_core && !connectNow()) {
            scheduleReconnect();
        }
    });
}

bool PwControl::connectNow()
{
    m_loop = pw_thread_loop_new("deepfilter-tray", nullptr);
    if (!m_loop) {
        return false;
    }
    m_context = pw_context_new(pw_thread_loop_get_loop(m_loop), nullptr, 0);
    if (!m_context || pw_thread_loop_start(m_loop) < 0) {
        disconnectNow();
        return false;
    }
    pw_thread_loop_lock(m_loop);
    m_core = pw_context_connect(m_context, nullptr, 0);
    if (!m_core) {
        pw_thread_loop_unlock(m_loop);
        disconnectNow();
        return false;
    }
    static const pw_core_events coreEvents = [] {
        pw_core_events e{};
        e.version = PW_VERSION_CORE_EVENTS;
        e.error = PwCallbacks::coreError;
        return e;
    }();
    static const pw_registry_events registryEvents = [] {
        pw_registry_events e{};
        e.version = PW_VERSION_REGISTRY_EVENTS;
        e.global = PwCallbacks::registryGlobal;
        e.global_remove = PwCallbacks::registryGlobalRemove;
        return e;
    }();
    auto *coreHook = new spa_hook{};
    auto *registryHook = new spa_hook{};
    m_coreHook = coreHook;
    m_registryHook = registryHook;
    pw_core_add_listener(m_core, coreHook, &coreEvents, this);
    m_registry = pw_core_get_registry(m_core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(m_registry, registryHook, &registryEvents, this);
    pw_thread_loop_unlock(m_loop);
    Q_EMIT connectionChanged(true);
    return true;
}

void PwControl::disconnectNow()
{
    const bool wasConnected = m_core != nullptr;
    if (m_loop) {
        pw_thread_loop_stop(m_loop); // no callbacks after this
    }
    QList<QPair<quint32, QString>> removed;
    for (Node *n : std::as_const(m_nodes)) {
        for (auto it = n->chains.cbegin(); it != n->chains.cend(); ++it) {
            removed.append({n->id, it.key()});
        }
        if (n->proxy) {
            pw_proxy_destroy(n->proxy);
        }
        delete n;
    }
    m_nodes.clear();
    for (Client *c : std::as_const(m_clients)) {
        if (c->proxy) {
            pw_proxy_destroy(c->proxy);
        }
        delete c;
    }
    m_clients.clear();
    if (m_registryHook) {
        spa_hook_remove(static_cast<spa_hook *>(m_registryHook));
        delete static_cast<spa_hook *>(m_registryHook);
        m_registryHook = nullptr;
    }
    if (m_registry) {
        pw_proxy_destroy(reinterpret_cast<pw_proxy *>(m_registry));
        m_registry = nullptr;
    }
    if (m_coreHook) {
        spa_hook_remove(static_cast<spa_hook *>(m_coreHook));
        delete static_cast<spa_hook *>(m_coreHook);
        m_coreHook = nullptr;
    }
    if (m_core) {
        pw_core_disconnect(m_core);
        m_core = nullptr;
    }
    if (m_context) {
        pw_context_destroy(m_context);
        m_context = nullptr;
    }
    if (m_loop) {
        pw_thread_loop_destroy(m_loop);
        m_loop = nullptr;
    }
    for (const auto &r : std::as_const(removed)) {
        Q_EMIT chainRemoved(r.first, r.second);
    }
    if (wasConnected) {
        Q_EMIT connectionChanged(false);
    }
}

void PwControl::nodeParams(Node *node, const QHash<QString, QMap<QString, double>> &byPrefix)
{
    // PipeWire thread: copy what the Qt side needs.
    node->chains = byPrefix;
    QList<DfChain> chains;
    for (auto it = byPrefix.cbegin(); it != byPrefix.cend(); ++it) {
        DfChain c;
        c.nodeId = node->id;
        c.prefix = it.key();
        c.nodeName = node->name;
        c.description = node->description;
        if (const Client *cl = m_clients.value(node->clientId)) {
            c.configName = cl->configName;
            c.pid = cl->pid;
        }
        c.channels = node->channels;
        c.values = it.value();
        chains.append(c);
    }
    QMetaObject::invokeMethod(
        this,
        [this, chains] {
            for (const DfChain &c : chains) {
                Q_EMIT chainChanged(c);
            }
        },
        Qt::QueuedConnection);
}

void PwControl::nodeGone(Node *node)
{
    const quint32 id = node->id;
    const QStringList prefixes = node->chains.keys();
    if (prefixes.isEmpty()) {
        return;
    }
    QMetaObject::invokeMethod(
        this,
        [this, id, prefixes] {
            for (const QString &p : prefixes) {
                Q_EMIT chainRemoved(id, p);
            }
        },
        Qt::QueuedConnection);
}

void PwControl::setControls(quint32 nodeId, const QString &prefix, const QMap<QString, double> &values)
{
    if (!m_loop || values.isEmpty()) {
        return;
    }
    pw_thread_loop_lock(m_loop);
    Node *n = m_nodes.value(nodeId);
    if (n && n->proxy) {
        uint8_t buffer[4096];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_pod_frame f[2];
        spa_pod_builder_push_object(&b, &f[0], SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
        spa_pod_builder_prop(&b, SPA_PROP_params, 0);
        spa_pod_builder_push_struct(&b, &f[1]);
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            const QByteArray key = (prefix + QLatin1Char(':') + it.key()).toUtf8();
            spa_pod_builder_string(&b, key.constData());
            spa_pod_builder_float(&b, float(it.value()));
        }
        spa_pod_builder_pop(&b, &f[1]);
        auto *pod = static_cast<spa_pod *>(spa_pod_builder_pop(&b, &f[0]));
        if (pod) {
            pw_node_set_param(reinterpret_cast<pw_node *>(n->proxy), SPA_PARAM_Props, 0, pod);
        }
    }
    pw_thread_loop_unlock(m_loop);
}
