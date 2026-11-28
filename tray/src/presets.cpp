#include "presets.h"

#include "controls.h"

#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>

// Stored in ~/.config/deepfilter-tray/presets.json (readable and editable by hand):
// { "presets": { "<name>": { "<port>": value, ... } }, "startPreset": { "<chain key>": "<name>" } }
namespace
{
QString path()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/deepfilter-tray/presets.json");
}

QJsonObject load()
{
    QFile f(path());
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(f.readAll()).object();
}

void store(const QJsonObject &o)
{
    QDir().mkpath(QFileInfo(path()).absolutePath());
    QSaveFile f(path());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
        f.commit();
    }
}

// PipeWire stores floats (0.02 -> 0.0199999996); keep 6 significant digits.
double tidy(double v)
{
    return QString::number(v, 'g', 6).toDouble();
}
} // namespace

QStringList Presets::names()
{
    QStringList result = load().value(QStringLiteral("presets")).toObject().keys();
    QCollator collator;
    collator.setNumericMode(true);
    std::sort(result.begin(), result.end(), collator);
    return result;
}

QMap<QString, double> Presets::values(const QString &name)
{
    const QJsonObject p = load().value(QStringLiteral("presets")).toObject().value(name).toObject();
    QMap<QString, double> v;
    for (const ControlInfo &ci : deepFilterControls()) {
        if (p.contains(ci.port)) {
            v.insert(ci.port, p.value(ci.port).toDouble());
        }
    }
    return v;
}

void Presets::save(const QString &name, const QMap<QString, double> &values)
{
    QJsonObject o = load();
    QJsonObject presets = o.value(QStringLiteral("presets")).toObject();
    QJsonObject p;
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        p.insert(it.key(), tidy(it.value()));
    }
    presets.insert(name, p);
    o.insert(QStringLiteral("presets"), presets);
    store(o);
}

void Presets::remove(const QString &name)
{
    QJsonObject o = load();
    QJsonObject presets = o.value(QStringLiteral("presets")).toObject();
    presets.remove(name);
    o.insert(QStringLiteral("presets"), presets);
    QJsonObject start = o.value(QStringLiteral("startPreset")).toObject();
    for (const QString &k : start.keys()) {
        if (start.value(k).toString() == name) {
            start.remove(k);
        }
    }
    o.insert(QStringLiteral("startPreset"), start);
    store(o);
}

QString Presets::matching(const QMap<QString, double> &values)
{
    for (const QString &name : names()) {
        const QMap<QString, double> p = Presets::values(name);
        if (p.isEmpty()) {
            continue;
        }
        bool equal = true;
        for (auto it = p.cbegin(); it != p.cend() && equal; ++it) {
            equal = values.contains(it.key()) && std::abs(values.value(it.key()) - it.value()) < 1e-4;
        }
        if (equal) {
            return name;
        }
    }
    return {};
}

QString Presets::startPreset(const QString &chainKey)
{
    return load().value(QStringLiteral("startPreset")).toObject().value(chainKey).toString();
}

void Presets::setStartPreset(const QString &chainKey, const QString &name)
{
    QJsonObject o = load();
    QJsonObject start = o.value(QStringLiteral("startPreset")).toObject();
    if (name.isEmpty()) {
        start.remove(chainKey);
    } else {
        start.insert(chainKey, name);
    }
    o.insert(QStringLiteral("startPreset"), start);
    store(o);
}
