// DeepFilter Tray: live tuning of the DeepFilter LADSPA plugin in PipeWire filter chains.
#include "configvalues.h"
#include "configwriter.h"
#include "metricsclient.h"
#include "presets.h"
#include "pwcontrol.h"
#include "tunerwindow.h"

#include <KStatusNotifierItem>

#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <cstdio>

namespace
{
QIcon appIcon()
{
    return QIcon::fromTheme(QStringLiteral("deepfilter-tray"), QIcon(QStringLiteral(":/icons/deepfilter-tray.svg")));
}

const QString kDesktopFile = QStringLiteral("io.github.gongsearch.DeepFilterTray.desktop");

QString autostartPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + QStringLiteral("/autostart/") + kDesktopFile;
}

bool setAutostart(bool on)
{
    const QString path = autostartPath();
    if (!on) {
        return !QFile::exists(path) || QFile::remove(path);
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const QString exe = QCoreApplication::applicationFilePath();
    f.write(QStringLiteral("[Desktop Entry]\nType=Application\nName=DeepFilter Tray\n"
                           "Comment=Live-tune the DeepFilterNet noise suppression\n"
                           "Exec=%1\nIcon=deepfilter-tray\nX-KDE-autostart-phase=2\n")
                .arg(exe)
                .toUtf8());
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("deepfilter-tray"));
    QApplication::setOrganizationName(QStringLiteral("deepfilter-tray"));
    QApplication::setApplicationDisplayName(QStringLiteral("DeepFilter Tray"));
    QApplication::setApplicationVersion(QStringLiteral(DFTRAY_VERSION));
    QApplication::setDesktopFileName(QStringLiteral("io.github.gongsearch.DeepFilterTray"));
    QApplication::setQuitOnLastWindowClosed(false);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Live tuning of the DeepFilter noise suppression in PipeWire filter chains."));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption listOpt(QStringLiteral("list"), QStringLiteral("Print the running DeepFilter instances and their controls, then exit."));
    QCommandLineOption setOpt(QStringLiteral("set"),
                              QStringLiteral("Set a control of every running DeepFilter instance (repeatable), then exit."),
                              QStringLiteral("port=value"));
    QCommandLineOption configOpt(QStringLiteral("from-config"),
                                 QStringLiteral("Reset every running DeepFilter instance to the values in its filter-chain configuration, then exit."));
    QCommandLineOption presetOpt(QStringLiteral("preset"), QStringLiteral("Apply a saved preset to every running DeepFilter instance, then exit."),
                                 QStringLiteral("name"));
    QCommandLineOption presetsOpt(QStringLiteral("presets"), QStringLiteral("List the saved presets, then exit."));
    parser.addOption(listOpt);
    parser.addOption(setOpt);
    parser.addOption(configOpt);
    parser.addOption(presetOpt);
    QCommandLineOption writeOpt(QStringLiteral("write-config"),
                                QStringLiteral("Write the current values (after --set/--preset/--from-config) of every running instance into "
                                               "its filter-chain configuration file (a backup is kept), then exit."));
    QCommandLineOption dryOpt(QStringLiteral("dry-run"), QStringLiteral("With --write-config: only show the file and the changes."));
    QCommandLineOption shotOpt(QStringLiteral("screenshot"),
                               QStringLiteral("Render the window (only the window, no desktop) to a PNG file, then exit."),
                               QStringLiteral("file"));
    parser.addOption(shotOpt);
    QCommandLineOption filterOpt(QStringLiteral("filter"), QStringLiteral("Show this filter (its node.name, see --list) in the window."),
                                 QStringLiteral("node.name"));
    parser.addOption(filterOpt);
    parser.addOption(presetsOpt);
    parser.addOption(writeOpt);
    parser.addOption(dryOpt);
    parser.process(app);

    if (parser.isSet(presetsOpt)) {
        for (const QString &name : Presets::names()) {
            std::printf("%s\n", qPrintable(name));
            const QMap<QString, double> v = Presets::values(name);
            for (auto it = v.cbegin(); it != v.cend(); ++it) {
                std::printf("  %s = %s\n", qPrintable(it.key()), qPrintable(QString::number(it.value())));
            }
        }
        return 0;
    }

    PwControl pw;

    if (parser.isSet(listOpt) || parser.isSet(setOpt) || parser.isSet(configOpt) || parser.isSet(presetOpt)
        || parser.isSet(writeOpt)) {
        // Command line mode: collect the instances for a moment, act, exit.
        QMap<QString, double> set;
        if (parser.isSet(presetOpt)) {
            set = Presets::values(parser.value(presetOpt));
            if (set.isEmpty()) {
                std::fprintf(stderr, "no preset \"%s\" (see --presets)\n", qPrintable(parser.value(presetOpt)));
                return 2;
            }
        }
        for (const QString &a : parser.values(setOpt)) {
            const int eq = a.lastIndexOf(QLatin1Char('='));
            bool ok = false;
            const double v = eq > 0 ? a.mid(eq + 1).toDouble(&ok) : 0.;
            if (!ok) {
                std::fprintf(stderr, "invalid --set %s (expected \"port=value\")\n", qPrintable(a));
                return 2;
            }
            set.insert(a.left(eq).trimmed(), v);
        }
        QList<DfChain> chains;
        QObject::connect(&pw, &PwControl::chainChanged, &app, [&chains](const DfChain &c) {
            for (DfChain &x : chains) {
                if (x.nodeId == c.nodeId && x.prefix == c.prefix) {
                    x = c;
                    return;
                }
            }
            chains.append(c);
        });
        pw.start();
        int rc = 0;
        QTimer::singleShot(700, &app, [&] {
            if (chains.isEmpty()) {
                std::fprintf(stderr, "no DeepFilter filter chain found\n");
                rc = 1;
            }
            bool changed = false;
            for (const DfChain &c : std::as_const(chains)) {
                QMap<QString, double> values;
                if (parser.isSet(configOpt)) {
                    QString error;
                    values = configuredValues(c, &error);
                    if (values.isEmpty()) {
                        std::fprintf(stderr, "%s: %s\n", qPrintable(c.description), qPrintable(error));
                        rc = 1;
                    }
                }
                for (auto it = set.cbegin(); it != set.cend(); ++it) {
                    values.insert(it.key(), it.value());
                }
                if (!values.isEmpty()) {
                    pw.setControls(c.nodeId, c.prefix, values);
                    changed = true;
                }
            }
            QTimer::singleShot(changed ? 500 : 0, &app, [&] {
                for (const DfChain &c : std::as_const(chains)) {
                    std::printf("%s (node %u \"%s\", plugin \"%s\", config %s)\n", qPrintable(c.description), c.nodeId, qPrintable(c.nodeName),
                                qPrintable(c.prefix), qPrintable(c.configName));
                    for (auto it = c.values.cbegin(); it != c.values.cend(); ++it) {
                        std::printf("  %s = %s\n", qPrintable(it.key()), qPrintable(QString::number(it.value())));
                    }
                    if (parser.isSet(writeOpt)) {
                        ConfigEdit edit;
                        QString error;
                        if (!prepareConfigEdit(c, c.values, &edit, &error)) {
                            std::fprintf(stderr, "  cannot write the config: %s\n", qPrintable(error));
                            rc = 1;
                            continue;
                        }
                        std::printf("  config file %s:\n", qPrintable(edit.file));
                        for (auto it = c.values.cbegin(); it != c.values.cend(); ++it) {
                            const bool had = edit.before.contains(it.key());
                            std::printf("    %s: %s -> %s\n", qPrintable(it.key()),
                                        had ? qPrintable(QString::number(edit.before.value(it.key()))) : "(not set)",
                                        qPrintable(QString::number(it.value())));
                        }
                        if (parser.isSet(dryOpt)) {
                            std::printf("  (dry run, nothing written)\n");
                            continue;
                        }
                        QString backup;
                        if (!commitConfigEdit(edit, &backup, &error)) {
                            std::fprintf(stderr, "  %s\n", qPrintable(error));
                            rc = 1;
                        } else {
                            std::printf("  written, backup %s\n", qPrintable(backup));
                        }
                    }
                }
                app.exit(rc);
            });
        });
        return app.exec();
    }

    MetricsClient metrics;
    TunerWindow window(&pw, &metrics);
    window.setWindowIcon(appIcon());
    if (parser.isSet(filterOpt)) {
        window.preferFilter(parser.value(filterOpt));
    }

    KStatusNotifierItem sni(QStringLiteral("deepfilter-tray"));
    sni.setCategory(KStatusNotifierItem::Hardware);
    sni.setTitle(QStringLiteral("DeepFilter"));
    QObject::connect(&sni, &KStatusNotifierItem::activateRequested, &window, [&window](bool, const QPoint &) {
        if (window.isVisible() && window.isActiveWindow()) {
            window.hide();
        } else {
            window.show();
            window.raise();
            window.activateWindow();
        }
    });

    auto *menu = sni.contextMenu();
    auto *tune = menu->addAction(QIcon::fromTheme(QStringLiteral("configure")), QStringLiteral("Tune..."));
    QObject::connect(tune, &QAction::triggered, &window, [&window] {
        window.show();
        window.raise();
        window.activateWindow();
    });
    auto *bypass = menu->addAction(QStringLiteral("Bypass noise reduction"));
    bypass->setCheckable(true);
    QObject::connect(bypass, &QAction::triggered, &window, [&window](bool on) { window.setBypassed(on); });
    auto *speechAction = menu->addAction(QStringLiteral("Show speech activity on the icon"));
    speechAction->setCheckable(true);
    speechAction->setChecked(QSettings().value(QStringLiteral("speechIndicator"), true).toBool());
    auto *presetMenu = menu->addMenu(QIcon::fromTheme(QStringLiteral("bookmarks")), QStringLiteral("Presets"));
    QObject::connect(presetMenu, &QMenu::aboutToShow, presetMenu, [presetMenu, &window] {
        presetMenu->clear();
        const QString active = window.currentPreset();
        const QStringList names = Presets::names();
        if (names.isEmpty()) {
            presetMenu->addAction(QStringLiteral("(no presets - save one in the window)"))->setEnabled(false);
        }
        for (const QString &name : names) {
            QAction *a = presetMenu->addAction(name);
            a->setCheckable(true);
            a->setChecked(name == active);
            a->setEnabled(window.hasChains());
            QObject::connect(a, &QAction::triggered, &window, [&window, name] { window.applyPreset(name); });
        }
    });
    menu->addSeparator();
    auto *autostart = menu->addAction(QStringLiteral("Start at login"));
    autostart->setCheckable(true);
    autostart->setChecked(QFile::exists(autostartPath()));
    QObject::connect(autostart, &QAction::triggered, autostart, [autostart](bool on) {
        if (!setAutostart(on)) {
            autostart->setChecked(!on);
        }
    });

    qint64 lastTooltip = 0;
    auto updateStatus = [&] {
        const bool any = window.hasChains();
        const bool off = window.bypassed();
        const bool speech = speechAction->isChecked() && window.speaking() && !off;
        sni.setStatus(any ? KStatusNotifierItem::Active : KStatusNotifierItem::Passive);
        // Installed icons are themed (Plasma recolours them); the built-in copies are the fallback.
        const QString name = off ? QStringLiteral("deepfilter-tray-bypass")
                                 : speech ? QStringLiteral("deepfilter-tray-speech")
                                          : QStringLiteral("deepfilter-tray");
        if (QIcon::hasThemeIcon(name)) {
            sni.setIconByName(name);
        } else {
            sni.setIconByPixmap(QIcon(QStringLiteral(":/icons/") + name + QStringLiteral(".svg")));
        }
        QString tip = window.statusText();
        const QString live = window.liveText();
        if (!live.isEmpty()) {
            tip += QStringLiteral("<br>Live: ") + live;
        }
        sni.setToolTip(appIcon(), QStringLiteral("DeepFilter noise suppression"), tip);
        lastTooltip = QDateTime::currentMSecsSinceEpoch();
        bypass->setEnabled(any);
        bypass->setChecked(off);
    };
    // Live values are only requested from the plugin while something shows them.
    auto updateWatching = [&] {
        metrics.setActive(window.isVisible() || speechAction->isChecked());
    };
    QObject::connect(&window, &TunerWindow::visibilityChanged, &metrics, updateWatching);
    QObject::connect(speechAction, &QAction::toggled, speechAction, [&](bool on) {
        QSettings().setValue(QStringLiteral("speechIndicator"), on);
        updateWatching();
        updateStatus();
    });
    QObject::connect(&window, &TunerWindow::speakingChanged, &sni, updateStatus);
    // Refresh the live line of the tooltip about once a second.
    QObject::connect(&metrics, &MetricsClient::metrics, &sni, [&] {
        if (QDateTime::currentMSecsSinceEpoch() - lastTooltip > 1000) {
            updateStatus();
        }
    });
    updateWatching();
    QObject::connect(&window, &TunerWindow::statusChanged, &sni, updateStatus);
    updateStatus();

    pw.start();
    if (parser.isSet(shotOpt)) {
        const QString file = parser.value(shotOpt);
        QTimer::singleShot(1000, &app, [&window, &app, &parser, &filterOpt, file] {
            window.show();
            QTimer::singleShot(parser.isSet(filterOpt) ? 3000 : 500, &app, [&window, &app, file] {
                app.exit(window.grab().save(file, "PNG") ? 0 : 1);
            });
        });
    }
    return app.exec();
}
