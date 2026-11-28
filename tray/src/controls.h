// The control ports of the DeepFilter LADSPA plugin (ladspa/src/lib.rs, CONTROL_PORTS).
#pragma once

#include <QList>
#include <QString>

struct ControlInfo {
    QString port;  // LADSPA port name, the key suffix in the filter-chain Props ("<node>:<port>")
    QString label; // shown in the window
    QString help;  // tooltip
    double min;
    double max;
    double step;
    int decimals;
    double defaultValue; // plugin default
};

const QList<ControlInfo> &deepFilterControls();
const ControlInfo *findControl(const QString &port);

// Port names used directly by the app.
inline const QString kAttenLimPort = QStringLiteral("Attenuation Limit (dB)");
inline const QString kMinBufferPort = QStringLiteral("Min Processing Buffer (frames)");
