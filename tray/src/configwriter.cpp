#include "configwriter.h"

#include "pwcontrol.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace
{
// Per character: true if it is code (not inside a comment or a string). PipeWire config files
// are SPA-JSON: '#' starts a comment up to the end of the line, strings are "..." with escapes.
QList<bool> codeMask(const QString &t, QList<bool> *commentMask)
{
    QList<bool> code(t.size(), true);
    QList<bool> comment(t.size(), false);
    bool inString = false;
    bool inComment = false;
    for (qsizetype i = 0; i < t.size(); ++i) {
        const QChar c = t.at(i);
        if (inComment) {
            comment[i] = true;
            code[i] = false;
            if (c == QLatin1Char('\n')) {
                inComment = false;
            }
            continue;
        }
        if (inString) {
            code[i] = false;
            if (c == QLatin1Char('\\')) {
                if (i + 1 < t.size()) {
                    code[++i] = false;
                }
            } else if (c == QLatin1Char('"')) {
                inString = false;
            }
            continue;
        }
        if (c == QLatin1Char('#')) {
            inComment = true;
            comment[i] = true;
            code[i] = false;
        } else if (c == QLatin1Char('"')) {
            inString = true;
            code[i] = false;
        }
    }
    *commentMask = comment;
    return code;
}

qsizetype enclosingOpen(const QString &t, const QList<bool> &code, qsizetype pos)
{
    int depth = 0;
    for (qsizetype i = pos - 1; i >= 0; --i) {
        if (!code[i]) {
            continue;
        }
        if (t.at(i) == QLatin1Char('}')) {
            ++depth;
        } else if (t.at(i) == QLatin1Char('{')) {
            if (depth == 0) {
                return i;
            }
            --depth;
        }
    }
    return -1;
}

qsizetype matchingClose(const QString &t, const QList<bool> &code, qsizetype open)
{
    int depth = 0;
    for (qsizetype i = open + 1; i < t.size(); ++i) {
        if (!code[i]) {
            continue;
        }
        if (t.at(i) == QLatin1Char('{')) {
            ++depth;
        } else if (t.at(i) == QLatin1Char('}')) {
            if (depth == 0) {
                return i;
            }
            --depth;
        }
    }
    return -1;
}

int depthAt(const QString &t, const QList<bool> &code, qsizetype from, qsizetype to)
{
    int depth = 0;
    for (qsizetype i = from; i < to; ++i) {
        if (code[i] && t.at(i) == QLatin1Char('{')) {
            ++depth;
        } else if (code[i] && t.at(i) == QLatin1Char('}')) {
            --depth;
        }
    }
    return depth;
}

QString lineIndent(const QString &t, qsizetype pos)
{
    qsizetype start = t.lastIndexOf(QLatin1Char('\n'), pos) + 1;
    QString indent;
    for (qsizetype i = start; i < t.size() && (t.at(i) == QLatin1Char(' ') || t.at(i) == QLatin1Char('\t')); ++i) {
        indent += t.at(i);
    }
    return indent;
}

QString formatValue(double v)
{
    if (v == double(qint64(v))) {
        return QString::number(qint64(v));
    }
    return QString::number(v, 'g', 6); // locale independent
}

struct Edit {
    qsizetype pos;
    qsizetype len;
    QString text;
};

const QString kNumber = QStringLiteral("([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)");
} // namespace

bool editConfigText(QString *text, const QString &nodeName, const QString &prefix, const QMap<QString, double> &values,
                    QMap<QString, double> *before)
{
    const QString &t = *text;
    QList<bool> comment;
    const QList<bool> code = codeMask(t, &comment);

    // The instance must be defined in this file: its node.name appears in code (as a value).
    if (!nodeName.isEmpty()) {
        const QRegularExpression nodeNameRe(QStringLiteral("(?<![\\w.])node\\.name\\s*[=:]?\\s*\"?") + QRegularExpression::escape(nodeName)
                                            + QStringLiteral("(?![\\w.-])"));
        bool found = false;
        for (auto it = nodeNameRe.globalMatch(t); it.hasNext();) {
            if (code[it.next().capturedStart()]) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }

    // The DeepFilter filter-graph node: `name = "<prefix>"` (not node.name), not in a comment,
    // in an object that uses the deep_filter plugin.
    const QString esc = QRegularExpression::escape(prefix);
    const QRegularExpression nameRe(QStringLiteral("(?<![\\w.])name\\s*[=:]?\\s*(?:\"") + esc + QStringLiteral("\"|") + esc
                                    + QStringLiteral("(?=[\\s,}]))"));
    qsizetype open = -1;
    qsizetype close = -1;
    for (auto it = nameRe.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        if (!code[m.capturedStart()]) {
            continue;
        }
        const qsizetype o = enclosingOpen(t, code, m.capturedStart());
        const qsizetype c = o < 0 ? -1 : matchingClose(t, code, o);
        if (c < 0) {
            continue;
        }
        const QString block = t.mid(o, c - o);
        if (block.contains(QStringLiteral("deep_filter"))) {
            open = o;
            close = c;
            break;
        }
    }
    if (open < 0) {
        return false;
    }

    // The control block directly inside the node.
    const QRegularExpression controlRe(QStringLiteral("(?<![\\w.])control\\s*[=:]?\\s*\\{"));
    qsizetype cOpen = -1;
    for (auto it = controlRe.globalMatch(t, open + 1); it.hasNext();) {
        const auto m = it.next();
        if (m.capturedStart() >= close) {
            break;
        }
        if (code[m.capturedStart()] && depthAt(t, code, open + 1, m.capturedStart()) == 0) {
            cOpen = m.capturedEnd() - 1;
            break;
        }
    }

    QList<Edit> edits;
    if (cOpen < 0) {
        // No control block: add one at the end of the node.
        const QString indent = lineIndent(t, open) + QStringLiteral("    ");
        QString block = indent + QStringLiteral("control = {\n");
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            block += indent + QStringLiteral("    \"") + it.key() + QStringLiteral("\" = ") + formatValue(it.value()) + QLatin1Char('\n');
        }
        block += indent + QStringLiteral("}\n");
        const qsizetype lineStart = t.lastIndexOf(QLatin1Char('\n'), close) + 1;
        const bool braceOnOwnLine = t.mid(lineStart, close - lineStart).trimmed().isEmpty();
        edits.append({braceOnOwnLine ? lineStart : close, 0, braceOnOwnLine ? block : QStringLiteral("\n") + block});
    } else {
        const qsizetype cClose = matchingClose(t, code, cOpen);
        if (cClose < 0) {
            return false;
        }
        QString missing;
        QString indent;
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            const QRegularExpression portRe(QStringLiteral("\"") + QRegularExpression::escape(it.key()) + QStringLiteral("\"\\s*[=:]?\\s*")
                                            + kNumber);
            bool done = false;
            for (auto pm = portRe.globalMatch(t, cOpen); pm.hasNext();) {
                const auto m = pm.next();
                if (m.capturedStart() >= cClose) {
                    break;
                }
                if (comment[m.capturedStart()] || depthAt(t, code, cOpen + 1, m.capturedStart()) != 0) {
                    continue;
                }
                before->insert(it.key(), m.captured(1).toDouble());
                edits.append({m.capturedStart(1), m.capturedLength(1), formatValue(it.value())});
                if (indent.isEmpty()) {
                    indent = lineIndent(t, m.capturedStart());
                }
                done = true;
                break;
            }
            if (!done) {
                missing += QStringLiteral("\"") + it.key() + QStringLiteral("\" = ") + formatValue(it.value());
                missing += QLatin1Char('\n');
            }
        }
        if (!missing.isEmpty()) {
            if (indent.isEmpty()) {
                indent = lineIndent(t, cOpen) + QStringLiteral("    ");
            }
            QString block;
            for (const QString &line : missing.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                block += indent + line + QLatin1Char('\n');
            }
            const qsizetype lineStart = t.lastIndexOf(QLatin1Char('\n'), cClose) + 1;
            const bool braceOnOwnLine = t.mid(lineStart, cClose - lineStart).trimmed().isEmpty();
            edits.append({braceOnOwnLine ? lineStart : cClose, 0, braceOnOwnLine ? block : QStringLiteral("\n") + block});
        }
    }
    std::sort(edits.begin(), edits.end(), [](const Edit &a, const Edit &b) {
        return a.pos > b.pos;
    });
    for (const Edit &e : std::as_const(edits)) {
        text->replace(e.pos, e.len, e.text);
    }
    return true;
}

bool prepareConfigEdit(const DfChain &chain, const QMap<QString, double> &values, ConfigEdit *edit, QString *error)
{
    const QString config = chain.configName.isEmpty() ? QStringLiteral("filter-chain.conf") : chain.configName;
    QProcess p;
    p.start(QStringLiteral("pw-config"), {QStringLiteral("-n"), config, QStringLiteral("-N"), QStringLiteral("paths")});
    if (!p.waitForFinished(5000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        *error = QStringLiteral("pw-config could not list the files of %1").arg(config);
        return false;
    }
    const QJsonObject paths = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
    // Later files (drop-ins) override earlier ones; search from the last one.
    // Keys: "config.path", then "override.<n>.<m>.config.path" in load order (QJsonObject keys
    // are sorted, which keeps that order for fewer than 10 entries per level).
    QStringList files;
    for (auto it = paths.constBegin(); it != paths.constEnd(); ++it) {
        files.append(it.value().toString());
    }
    for (auto it = files.crbegin(); it != files.crend(); ++it) {
        QFile f(*it);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        QString text = QString::fromUtf8(f.readAll());
        QMap<QString, double> before;
        if (!editConfigText(&text, chain.nodeName, chain.prefix, values, &before)) {
            continue;
        }
        if (!QFileInfo(*it).isWritable() || !QFileInfo(QFileInfo(*it).absolutePath()).isWritable()) {
            *error = QStringLiteral("%1 defines this filter but is not writable. Copy it to %2/pipewire/%3.d/ and restart "
                                    "the filter chain, then try again.")
                         .arg(*it, QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation), config);
            return false;
        }
        edit->file = *it;
        edit->before = before;
        edit->newText = text;
        return true;
    }
    *error = QStringLiteral("no file of %1 defines the DeepFilter node \"%2\" of \"%3\"").arg(config, chain.prefix, chain.nodeName);
    return false;
}

bool commitConfigEdit(const ConfigEdit &edit, QString *backup, QString *error)
{
    *backup = edit.file + QStringLiteral(".bak-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    if (!QFile::copy(edit.file, *backup)) {
        *error = QStringLiteral("cannot create the backup %1").arg(*backup);
        return false;
    }
    QSaveFile f(edit.file);
    if (!f.open(QIODevice::WriteOnly) || f.write(edit.newText.toUtf8()) < 0 || !f.commit()) {
        *error = QStringLiteral("cannot write %1: %2").arg(edit.file, f.errorString());
        return false;
    }
    return true;
}
