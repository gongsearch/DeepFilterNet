// Reads the control values a DeepFilter instance is configured with in its filter-chain
// configuration (all drop-ins merged by PipeWire's own pw-config).
#pragma once

#include <QMap>
#include <QString>

struct DfChain;

// Returns the configured controls (port -> value); ports the configuration doesn't set get the
// plugin default. On failure the map is empty and *error says why.
QMap<QString, double> configuredValues(const DfChain &chain, QString *error);
