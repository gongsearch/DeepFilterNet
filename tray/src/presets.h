// Named presets of the DeepFilter controls, shared by all filter instances.
#pragma once

#include <QMap>
#include <QString>
#include <QStringList>

namespace Presets
{
QStringList names(); // sorted
QMap<QString, double> values(const QString &name);
void save(const QString &name, const QMap<QString, double> &values);
void remove(const QString &name);
// The preset whose values all equal `values`, or an empty string.
QString matching(const QMap<QString, double> &values);

// Per filter instance (chain key): preset applied when the filter starts ("" = keep the
// configured values).
QString startPreset(const QString &chainKey);
void setStartPreset(const QString &chainKey, const QString &name);
}
