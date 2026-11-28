// Writes control values into the filter-chain configuration file that defines a DeepFilter
// instance. Only the numbers in the `control = { ... }` block of the DeepFilter filter-graph node
// are changed (missing ports are added); comments and formatting stay as they are.
#pragma once

#include <QMap>
#include <QString>

struct DfChain;

struct ConfigEdit {
    QString file;                // the configuration file that defines the instance
    QMap<QString, double> before; // port -> value written in the file now (missing: not set)
    QString newText;             // file content with the new values
};

// Finds the file and prepares the new content. Returns false with *error on failure.
bool prepareConfigEdit(const DfChain &chain, const QMap<QString, double> &values, ConfigEdit *edit, QString *error);

// Writes newText (keeps a timestamped backup next to the file). *backup receives its path.
bool commitConfigEdit(const ConfigEdit &edit, QString *backup, QString *error);

// Exposed for tests: edits `text` in place; false if the DeepFilter node is not in it.
bool editConfigText(QString *text, const QString &nodeName, const QString &prefix, const QMap<QString, double> &values,
                    QMap<QString, double> *before);
