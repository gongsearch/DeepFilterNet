// DeepFilter Tray: live tuning of the DeepFilter LADSPA plugin in PipeWire filter chains.
#include "configvalues.h"
#include "pwcontrol.h"
#include "tunerwindow.h"

#include <KStatusNotifierItem>

#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QMenu>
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
    parser.addOption(listOpt);
    parser.addOption(setOpt);
    parser.addOption(configOpt);
    parser.process(app);

    PwControl pw;

    if (parser.isSet(listOpt) || parser.isSet(setOpt) || parser.isSet(configOpt)) {
        // Command line mode: collect the instances for a moment, act, exit.
        QMap<QString, double> set;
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
                }
                app.exit(rc);
            });
        });
        return app.exec();
    }

    TunerWindow window(&pw);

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
    menu->addSeparator();
    auto *autostart = menu->addAction(QStringLiteral("Start at login"));
    autostart->setCheckable(true);
    autostart->setChecked(QFile::exists(autostartPath()));
    QObject::connect(autostart, &QAction::triggered, autostart, [autostart](bool on) {
        if (!setAutostart(on)) {
            autostart->setChecked(!on);
        }
    });

    auto updateStatus = [&] {
        const bool any = window.hasChains();
        const bool off = window.bypassed();
        sni.setStatus(any ? KStatusNotifierItem::Active : KStatusNotifierItem::Passive);
        // Installed icons are themed (Plasma recolours them); the built-in copies are the fallback.
        const QString name = off ? QStringLiteral("deepfilter-tray-bypass") : QStringLiteral("deepfilter-tray");
        if (QIcon::hasThemeIcon(name)) {
            sni.setIconByName(name);
        } else {
            sni.setIconByPixmap(QIcon(QStringLiteral(":/icons/") + name + QStringLiteral(".svg")));
        }
        sni.setToolTip(appIcon(), QStringLiteral("DeepFilter noise suppression"), window.statusText());
        bypass->setEnabled(any);
        bypass->setChecked(off);
    };
    QObject::connect(&window, &TunerWindow::statusChanged, &sni, updateStatus);
    updateStatus();

    pw.start();
    return app.exec();
}
