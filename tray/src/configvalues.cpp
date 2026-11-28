#include "configvalues.h"

#include "controls.h"
#include "pwcontrol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>

namespace
{
QString str(const QJsonValue &v)
{
    return v.toString();
}

// The module arguments that created this node (capture or playback side, or node.name).
bool moduleOwnsNode(const QJsonObject &args, const QString &nodeName)
{
    return str(args.value(QStringLiteral("node.name"))) == nodeName
        || str(args.value(QStringLiteral("capture.props")).toObject().value(QStringLiteral("node.name"))) == nodeName
        || str(args.value(QStringLiteral("playback.props")).toObject().value(QStringLiteral("node.name"))) == nodeName;
}

void collectModules(const QJsonValue &v, QList<QJsonObject> *out)
{
    if (v.isArray()) {
        for (const QJsonValue &e : v.toArray()) {
            collectModules(e, out);
        }
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        if (o.contains(QStringLiteral("context.modules"))) {
            collectModules(o.value(QStringLiteral("context.modules")), out);
        } else if (str(o.value(QStringLiteral("name"))) == QStringLiteral("libpipewire-module-filter-chain")) {
            out->append(o);
        }
    }
}
} // namespace

QMap<QString, double> configuredValues(const DfChain &chain, QString *error)
{
    const QString config = chain.configName.isEmpty() ? QStringLiteral("filter-chain.conf") : chain.configName;
    QProcess p;
    p.start(QStringLiteral("pw-config"),
            {QStringLiteral("-n"), config, QStringLiteral("-r"), QStringLiteral("-N"), QStringLiteral("merge"),
             QStringLiteral("context.modules")});
    if (!p.waitForFinished(5000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        *error = QStringLiteral("pw-config could not read %1: %2")
                     .arg(config, QString::fromUtf8(p.readAllStandardError()).trimmed().left(200));
        return {};
    }
    // pw-config passes numbers through as written; "+2.0" (valid in PipeWire's SPA-JSON) is not
    // valid JSON. Strings in these configs don't contain ": +<digit>", so this is safe enough.
    QString text = QString::fromUtf8(p.readAllStandardOutput());
    static const QRegularExpression plus(QStringLiteral("([:\\[,]\\s*)\\+(?=[0-9.])"));
    text.replace(plus, QStringLiteral("\\1"));
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &perr);
    if (doc.isNull()) {
        *error = QStringLiteral("cannot parse the output of pw-config: %1").arg(perr.errorString());
        return {};
    }
    QList<QJsonObject> modules;
    collectModules(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()), &modules);
    for (const QJsonObject &m : std::as_const(modules)) {
        const QJsonObject args = m.value(QStringLiteral("args")).toObject();
        if (!moduleOwnsNode(args, chain.nodeName)) {
            continue;
        }
        const QJsonArray nodes = args.value(QStringLiteral("filter.graph")).toObject().value(QStringLiteral("nodes")).toArray();
        for (const QJsonValue &nv : nodes) {
            const QJsonObject node = nv.toObject();
            if (str(node.value(QStringLiteral("name"))) != chain.prefix) {
                continue;
            }
            const QJsonObject control = node.value(QStringLiteral("control")).toObject();
            QMap<QString, double> values;
            for (const ControlInfo &ci : deepFilterControls()) {
                values.insert(ci.port, control.contains(ci.port) ? control.value(ci.port).toDouble() : ci.defaultValue);
            }
            return values;
        }
        *error = QStringLiteral("%1 has no filter node \"%2\"").arg(config, chain.prefix);
        return {};
    }
    *error = QStringLiteral("no filter-chain module for node \"%1\" in %2").arg(chain.nodeName, config);
    return {};
}
