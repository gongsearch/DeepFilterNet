#include "tunerwindow.h"

#include "configvalues.h"
#include "configwriter.h"
#include "controls.h"
#include "livewidgets.h"
#include "presets.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDateTime>
#include <QFileInfo>
#include <QGroupBox>
#include <QLineEdit>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace
{
int toSlider(const ControlInfo &c, double v)
{
    return int(std::lround((v - c.min) / c.step));
}
double fromSlider(const ControlInfo &c, int s)
{
    return c.min + s * c.step;
}
QString fmt(const ControlInfo &c, double v)
{
    return QString::number(v, 'f', c.decimals);
}
QString latencyText(double frames)
{
    return QStringLiteral("Output latency: %1 ms + model lookahead").arg((1. + frames) * 10., 0, 'f', 0);
}
} // namespace

namespace
{
bool isThreshold(const QString &port)
{
    return port.contains(QStringLiteral("threshold"));
}

// The control whose threshold decided the stage, or "" (see the plugin's apply_stages).
QString decidingPort(int stage)
{
    switch (stage) {
    case DfMetrics::NoiseOnly:
        return QStringLiteral("Min processing threshold (dB)");
    case DfMetrics::Clean:
        return QStringLiteral("Max ERB processing threshold (dB)");
    case DfMetrics::Erb:
        return QStringLiteral("Max DF processing threshold (dB)");
    case DfMetrics::Bypass:
        return kAttenLimPort;
    default:
        return QString();
    }
}

QString stageText(int stage)
{
    switch (stage) {
    case DfMetrics::Silence:
        return QStringLiteral("Silence: network paused");
    case DfMetrics::Bypass:
        return QStringLiteral("Bypass: passed unprocessed");
    case DfMetrics::NoiseOnly:
        return QStringLiteral("Noise only: muted");
    case DfMetrics::Clean:
        return QStringLiteral("Clean speech: passed unprocessed");
    case DfMetrics::Erb:
        return QStringLiteral("Processed: ERB stage only");
    default:
        return QStringLiteral("Processed: ERB + deep filter");
    }
}

QString dbText(double db)
{
    return db <= -119. ? QStringLiteral("-inf") : QString::number(db, 'f', 0);
}
} // namespace

TunerWindow::TunerWindow(PwControl *pw, MetricsClient *metrics, QWidget *parent)
    : QWidget(parent)
    , m_pw(pw)
    , m_metrics(metrics)
    , m_sendTimer(new QTimer(this))
{
    m_staleTimer = new QTimer(this);
    auto *layout = new QVBoxLayout(this);

    auto *top = new QGridLayout;
    m_chainLabel = new QLabel(QStringLiteral("Filter:"));
    m_chainCombo = new QComboBox;
    top->addWidget(m_chainLabel, 0, 0);
    top->addWidget(m_chainCombo, 0, 1, 1, 3);
    top->addWidget(new QLabel(QStringLiteral("Preset:")), 1, 0);
    m_presetCombo = new QComboBox;
    m_presetCombo->setToolTip(QStringLiteral("Choose a preset to apply it. Shows the preset that matches the current values."));
    auto *savePreset = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save-as")), QStringLiteral("Save as..."));
    savePreset->setToolTip(QStringLiteral("Save the current values as a named preset."));
    m_deletePreset = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), QString());
    m_deletePreset->setToolTip(QStringLiteral("Delete the selected preset."));
    top->addWidget(m_presetCombo, 1, 1);
    top->addWidget(savePreset, 1, 2);
    top->addWidget(m_deletePreset, 1, 3);
    top->setColumnStretch(1, 1);
    layout->addLayout(top);

    m_emptyLabel = new QLabel(QStringLiteral(
        "No PipeWire filter chain with the DeepFilter plugin is running.\n"
        "Start it (e.g. systemctl --user start pipewire-filter-chain) and it appears here."));
    m_emptyLabel->setWordWrap(true);
    layout->addWidget(m_emptyLabel);

    m_controlsBox = new QWidget;
    auto *grid = new QGridLayout(m_controlsBox);
    grid->setContentsMargins(0, 6, 0, 0);
    int row = 0;
    for (const ControlInfo &c : deepFilterControls()) {
        auto *label = new QLabel(c.label);
        label->setToolTip(c.help);
        {
            // The deciding threshold is shown in bold: reserve that width so the sliders stay put.
            QFont bold = label->font();
            bold.setBold(true);
            label->setMinimumWidth(QFontMetrics(bold).horizontalAdvance(c.label) + 2);
        }
        MarkerSlider *marker = isThreshold(c.port) ? new MarkerSlider(Qt::Horizontal) : nullptr;
        QSlider *slider = marker ? marker : new QSlider(Qt::Horizontal);
        slider->setRange(0, toSlider(c, c.max));
        slider->setMinimumWidth(220);
        slider->setToolTip(c.help);
        auto *spin = new QDoubleSpinBox;
        spin->setRange(c.min, c.max);
        spin->setSingleStep(c.step);
        spin->setDecimals(c.decimals);
        spin->setToolTip(c.help);
        grid->addWidget(label, row, 0);
        grid->addWidget(slider, row, 1);
        grid->addWidget(spin, row, 2);
        m_rows.append({&c, slider, spin, label, marker});
        const ControlInfo *info = &c;
        connect(slider, &QSlider::valueChanged, this, [this, spin, info](int s) {
            if (m_updating) {
                return;
            }
            const double v = fromSlider(*info, s);
            m_updating = true;
            spin->setValue(v);
            m_updating = false;
            userChanged(info->port, v);
        });
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, slider, info](double v) {
            if (m_updating) {
                return;
            }
            m_updating = true;
            slider->setValue(toSlider(*info, v));
            m_updating = false;
            userChanged(info->port, v);
        });
        ++row;
    }
    m_latencyLabel = new QLabel;
    m_latencyLabel->setEnabled(false);
    grid->addWidget(m_latencyLabel, row++, 1, 1, 2);
    layout->addWidget(m_controlsBox);

    m_liveBox = new QGroupBox(QStringLiteral("Live"));
    auto *live = new QGridLayout(m_liveBox);
    m_inMeter = new LevelMeter;
    m_outMeter = new LevelMeter;
    m_inLabel = new QLabel;
    m_outLabel = new QLabel;
    m_stageBar = new StageBar;
    m_stageLabel = new QLabel;
    m_liveInfo = new QLabel;
    m_liveInfo->setWordWrap(true);
    // Nothing may change size while the values change: fixed meter widths, a fixed right-aligned
    // value column wide enough for the longest text, tabular digits, a fixed info height.
    QFont tabular = font();
    tabular.setFeature(QFont::Tag("tnum"), 1);
    int valueWidth = 0;
    for (int st = 0; st < DfMetrics::StageCount; ++st) {
        valueWidth = std::max(valueWidth, QFontMetrics(tabular).horizontalAdvance(stageText(st)));
    }
    valueWidth = std::max(valueWidth, QFontMetrics(tabular).horizontalAdvance(QStringLiteral("-inf / -inf dBFS")));
    valueWidth = std::max(valueWidth, QFontMetrics(tabular).horizontalAdvance(QStringLiteral("-120 / -120 dBFS")));
    for (QLabel *l : {m_inLabel, m_outLabel, m_stageLabel}) {
        l->setFont(tabular);
        l->setFixedWidth(valueWidth + 4);
        l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }
    m_liveInfo->setFont(tabular);
    m_liveInfo->setFixedHeight(QFontMetrics(tabular).lineSpacing() * 2 + 4);
    m_liveInfo->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    for (QWidget *w : std::initializer_list<QWidget *>{m_inMeter, m_outMeter, m_stageBar}) {
        w->setFixedWidth(240);
    }
    auto *inName = new QLabel(QStringLiteral("DeepFilter input"));
    inName->setToolTip(QStringLiteral("Level going into the plugin: RMS bar, peak line (-60 ... 0 dBFS)."));
    auto *outName = new QLabel(QStringLiteral("DeepFilter output"));
    outName->setToolTip(QStringLiteral("Level coming out of the plugin."));
    auto *stageName = new QLabel(QStringLiteral("Processing"));
    stageName->setToolTip(QStringLiteral(
        "What the plugin did in the last 100 ms. Grey: silence or bypass, red: noise only (muted), light blue: "
        "clean speech (passed unprocessed), blue: ERB stage only, green: ERB + deep filter. The orange marker under the threshold sliders "
        "is the current estimated SNR; the threshold that decides is shown in bold."));
    live->addWidget(inName, 0, 0);
    live->addWidget(m_inMeter, 0, 1);
    live->addWidget(m_inLabel, 0, 2);
    live->addWidget(outName, 1, 0);
    live->addWidget(m_outMeter, 1, 1);
    live->addWidget(m_outLabel, 1, 2);
    live->addWidget(stageName, 2, 0);
    live->addWidget(m_stageBar, 2, 1);
    live->addWidget(m_stageLabel, 2, 2);
    live->addWidget(m_liveInfo, 3, 0, 1, 3);
    live->setColumnStretch(3, 1); // free space after the value column: meters and values stay together
    layout->addWidget(m_liveBox);
    connect(m_metrics, &MetricsClient::metrics, this, &TunerWindow::onMetrics);
    m_staleTimer->setInterval(500);
    connect(m_staleTimer, &QTimer::timeout, this, [this] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_speaking && now - m_lastSpeechMs > 400) {
            m_speaking = false;
            Q_EMIT speakingChanged(false);
        }
        if (now - m_lastMetricsMs > 1500) {
            clearLive();
        }
    });
    m_staleTimer->start();
    clearLive();

    m_bypass = new QCheckBox(QStringLiteral("Bypass (no noise reduction)"));
    connect(m_bypass, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_updating) {
            setBypassed(on);
        }
    });
    layout->addWidget(m_bypass);

    auto *startRow = new QHBoxLayout;
    startRow->addWidget(new QLabel(QStringLiteral("When the filter starts:")));
    m_startCombo = new QComboBox;
    m_startCombo->setToolTip(QStringLiteral(
        "What this app does when this filter chain (re)starts while it is running: keep the values of the "
        "configuration file, or apply a preset."));
    startRow->addWidget(m_startCombo, 1);
    layout->addLayout(startRow);

    auto *buttons = new QHBoxLayout;
    auto *configured = new QPushButton(QIcon::fromTheme(QStringLiteral("document-revert")), QStringLiteral("From config"));
    configured->setToolTip(QStringLiteral(
        "Set all controls to the values in the filter-chain configuration files (read now; controls the "
        "configuration doesn't set get the plugin default)."));
    auto *defaults = new QPushButton(QStringLiteral("Plugin defaults"));
    defaults->setToolTip(QStringLiteral("Set all controls to the plugin's built-in defaults."));
    m_writeConfig = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), QStringLiteral("Write to config..."));
    m_writeConfig->setToolTip(QStringLiteral(
        "Write the current values into the filter-chain configuration file, so they are used at every start "
        "(a backup of the file is kept)."));
    auto *close = new QPushButton(QStringLiteral("Close"));
    buttons->addWidget(configured);
    buttons->addWidget(defaults);
    buttons->addStretch(1);
    buttons->addWidget(m_writeConfig);
    buttons->addWidget(close);
    layout->addLayout(buttons);

    connect(configured, &QPushButton::clicked, this, &TunerWindow::applyConfigured);
    connect(defaults, &QPushButton::clicked, this, &TunerWindow::applyDefaults);
    connect(m_writeConfig, &QPushButton::clicked, this, &TunerWindow::writeToConfig);
    connect(close, &QPushButton::clicked, this, &QWidget::hide);
    connect(savePreset, &QPushButton::clicked, this, &TunerWindow::savePresetAs);
    connect(m_deletePreset, &QPushButton::clicked, this, &TunerWindow::deletePreset);
    connect(m_presetCombo, &QComboBox::activated, this, [this](int i) {
        const QString name = m_presetCombo->itemData(i).toString();
        if (!name.isEmpty()) {
            applyPreset(name);
        }
    });
    connect(m_startCombo, &QComboBox::activated, this, [this](int i) {
        if (const DfChain *c = current()) {
            Presets::setStartPreset(c->key(), m_startCombo->itemData(i).toString());
        }
    });

    // Coalesce slider movement: at most one set_param per 30 ms.
    m_sendTimer->setSingleShot(true);
    m_sendTimer->setInterval(30);
    connect(m_sendTimer, &QTimer::timeout, this, &TunerWindow::flush);

    connect(m_chainCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (!m_updating && i >= 0) {
            m_currentKey = m_chainCombo->itemData(i).toString();
            showValues();
        }
    });
    connect(m_pw, &PwControl::chainChanged, this, &TunerWindow::onChainChanged);
    connect(m_pw, &PwControl::chainRemoved, this, &TunerWindow::onChainRemoved);

    rebuildChainCombo();
    showValues();
}

const DfChain *TunerWindow::current() const
{
    for (const DfChain &c : m_chains) {
        if (c.key() == m_currentKey) {
            return &c;
        }
    }
    return nullptr;
}

DfChain *TunerWindow::current()
{
    return const_cast<DfChain *>(std::as_const(*this).current());
}

void TunerWindow::onChainChanged(const DfChain &chain)
{
    DfChain *existing = nullptr;
    for (DfChain &c : m_chains) {
        if (c.nodeId == chain.nodeId && c.prefix == chain.prefix) {
            existing = &c;
        }
    }
    const bool isNew = !existing;
    if (isNew) {
        m_chains.append(chain);
        existing = &m_chains.last();
        if (m_currentKey.isEmpty() || (!m_preferredNode.isEmpty() && chain.nodeName == m_preferredNode)) {
            m_currentKey = chain.key();
        }
        rebuildChainCombo();
        // A new node = the filter chain started (or this app did): apply the start preset.
        const QString preset = Presets::startPreset(chain.key());
        const QMap<QString, double> values = preset.isEmpty() ? QMap<QString, double>() : Presets::values(preset);
        if (!values.isEmpty()) {
            m_pw->setControls(chain.nodeId, chain.prefix, values);
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                existing->values.insert(it.key(), it.value());
            }
        }
    } else {
        existing->values = chain.values;
        existing->description = chain.description;
        existing->nodeName = chain.nodeName;
        existing->configName = chain.configName;
        // Values the user just changed but that were not echoed back yet stay as the user set them.
        for (auto it = m_pending.value(existing->key()).cbegin(); it != m_pending.value(existing->key()).cend(); ++it) {
            existing->values.insert(it.key(), it.value());
        }
    }
    if (existing->key() == m_currentKey) {
        showValues();
    }
    Q_EMIT statusChanged();
}

void TunerWindow::onChainRemoved(quint32 nodeId, const QString &prefix)
{
    for (int i = 0; i < m_chains.size(); ++i) {
        if (m_chains[i].nodeId == nodeId && m_chains[i].prefix == prefix) {
            m_chains.removeAt(i);
            break;
        }
    }
    if (!current()) {
        m_currentKey = m_chains.isEmpty() ? QString() : m_chains.first().key();
    }
    rebuildChainCombo();
    showValues();
    Q_EMIT statusChanged();
}

void TunerWindow::rebuildChainCombo()
{
    m_updating = true;
    m_chainCombo->clear();
    for (const DfChain &c : std::as_const(m_chains)) {
        QString text = c.description;
        if (m_chains.size() > 1) {
            text += QStringLiteral(" (") + c.prefix + QLatin1Char(')');
        }
        m_chainCombo->addItem(text, c.key());
        if (c.key() == m_currentKey) {
            m_chainCombo->setCurrentIndex(m_chainCombo->count() - 1);
        }
    }
    m_updating = false;
    const bool several = m_chains.size() > 1;
    m_chainCombo->setVisible(several);
    m_chainLabel->setVisible(several);
}

void TunerWindow::rebuildPresetCombos()
{
    const QStringList names = Presets::names();
    const QString matching = currentPreset();
    m_presetCombo->clear();
    if (matching.isEmpty()) {
        m_presetCombo->addItem(names.isEmpty() ? QStringLiteral("(no presets yet)") : QStringLiteral("(custom values)"), QString());
    }
    for (const QString &n : names) {
        m_presetCombo->addItem(n, n);
        if (n == matching) {
            m_presetCombo->setCurrentIndex(m_presetCombo->count() - 1);
        }
    }
    m_deletePreset->setEnabled(!matching.isEmpty());

    const DfChain *c = current();
    const QString start = c ? Presets::startPreset(c->key()) : QString();
    m_startCombo->clear();
    m_startCombo->addItem(QStringLiteral("Keep the configured values"), QString());
    for (const QString &n : names) {
        m_startCombo->addItem(QStringLiteral("Apply preset \"%1\"").arg(n), n);
        if (n == start) {
            m_startCombo->setCurrentIndex(m_startCombo->count() - 1);
        }
    }
    m_startCombo->setEnabled(c);
}

void TunerWindow::showValues()
{
    const DfChain *c = current();
    m_emptyLabel->setVisible(!c);
    m_controlsBox->setEnabled(c);
    m_bypass->setEnabled(c);
    m_presetCombo->setEnabled(c);
    m_writeConfig->setEnabled(c);
    setWindowTitle(c ? c->description : QString());
    m_updating = true;
    for (const Row &r : std::as_const(m_rows)) {
        if (r.slider->isSliderDown()) {
            continue; // don't fight the user's drag
        }
        const double v = c ? c->values.value(r.info->port, r.info->defaultValue) : r.info->defaultValue;
        r.slider->setValue(toSlider(*r.info, v));
        r.spin->setValue(v);
    }
    m_latencyLabel->setText(latencyText(c ? c->values.value(kMinBufferPort, 1.) : 1.));
    m_bypass->setChecked(bypassed());
    rebuildPresetCombos();
    m_updating = false;
}

void TunerWindow::userChanged(const QString &port, double value)
{
    DfChain *c = current();
    if (!c) {
        return;
    }
    m_pending[c->key()].insert(port, value);
    c->values.insert(port, value);
    if (!m_sendTimer->isActive()) {
        m_sendTimer->start();
    }
    const bool wasUpdating = m_updating;
    m_updating = true;
    m_bypass->setChecked(bypassed());
    m_latencyLabel->setText(latencyText(c->values.value(kMinBufferPort, 1.)));
    rebuildPresetCombos();
    m_updating = wasUpdating;
    Q_EMIT statusChanged();
}

void TunerWindow::setValues(const QMap<QString, double> &values)
{
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        userChanged(it.key(), it.value());
    }
    showValues();
}

void TunerWindow::flush()
{
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) {
        for (const DfChain &c : std::as_const(m_chains)) {
            if (c.key() == it.key()) {
                m_pw->setControls(c.nodeId, c.prefix, it.value());
            }
        }
    }
    m_pending.clear();
}

bool TunerWindow::bypassed() const
{
    const DfChain *c = current();
    return c && c->values.value(kAttenLimPort, 100.) <= 0.;
}

void TunerWindow::setBypassed(bool on)
{
    DfChain *c = current();
    if (!c || on == bypassed()) {
        return;
    }
    double v = 0.;
    if (on) {
        m_bypassRestore.insert(c->key(), c->values.value(kAttenLimPort, 100.));
    } else {
        v = m_bypassRestore.value(c->key(), 100.);
        if (v <= 0.) {
            v = 100.;
        }
    }
    userChanged(kAttenLimPort, v);
    showValues();
}

QString TunerWindow::currentPreset() const
{
    const DfChain *c = current();
    return c ? Presets::matching(c->values) : QString();
}

void TunerWindow::applyPreset(const QString &name)
{
    const QMap<QString, double> values = Presets::values(name);
    if (current() && !values.isEmpty()) {
        setValues(values);
    }
}

void TunerWindow::preferFilter(const QString &nodeName)
{
    m_preferredNode = nodeName;
}

void TunerWindow::applyDefaults()
{
    QMap<QString, double> values;
    for (const ControlInfo &ci : deepFilterControls()) {
        values.insert(ci.port, ci.defaultValue);
    }
    setValues(values);
}

void TunerWindow::applyConfigured()
{
    const DfChain *c = current();
    if (!c) {
        return;
    }
    QString error;
    const QMap<QString, double> values = configuredValues(*c, &error);
    if (values.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("DeepFilter Tray"), QStringLiteral("Cannot read the configured values:\n") + error);
        return;
    }
    setValues(values);
}

void TunerWindow::savePresetAs()
{
    const DfChain *c = current();
    if (!c) {
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Save preset"), QStringLiteral("Preset name:"), QLineEdit::Normal,
                                               currentPreset(), &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    if (Presets::names().contains(name)
        && QMessageBox::question(this, QStringLiteral("Save preset"), QStringLiteral("Replace the preset \"%1\"?").arg(name))
            != QMessageBox::Yes) {
        return;
    }
    QMap<QString, double> values;
    for (const ControlInfo &ci : deepFilterControls()) {
        values.insert(ci.port, c->values.value(ci.port, ci.defaultValue));
    }
    Presets::save(name, values);
    showValues();
    Q_EMIT statusChanged();
}

void TunerWindow::deletePreset()
{
    const QString name = currentPreset();
    if (name.isEmpty()
        || QMessageBox::question(this, QStringLiteral("Delete preset"), QStringLiteral("Delete the preset \"%1\"?").arg(name))
            != QMessageBox::Yes) {
        return;
    }
    Presets::remove(name);
    showValues();
    Q_EMIT statusChanged();
}

void TunerWindow::writeToConfig()
{
    flush();
    const DfChain *c = current();
    if (!c) {
        return;
    }
    QMap<QString, double> values;
    for (const ControlInfo &ci : deepFilterControls()) {
        values.insert(ci.port, c->values.value(ci.port, ci.defaultValue));
    }
    ConfigEdit edit;
    QString error;
    if (!prepareConfigEdit(*c, values, &edit, &error)) {
        QMessageBox::warning(this, QStringLiteral("Write to config"), error);
        return;
    }
    QString changes;
    for (const ControlInfo &ci : deepFilterControls()) {
        const double v = values.value(ci.port);
        const bool had = edit.before.contains(ci.port);
        if (had && std::abs(edit.before.value(ci.port) - v) < 1e-4) {
            continue;
        }
        changes += QStringLiteral("<li>%1: %2 &rarr; <b>%3</b></li>")
                       .arg(ci.port.toHtmlEscaped(), had ? fmt(ci, edit.before.value(ci.port)) : QStringLiteral("(not set)"), fmt(ci, v));
    }
    if (changes.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Write to config"),
                                 QStringLiteral("%1 already contains these values.").arg(edit.file.toHtmlEscaped()));
        return;
    }
    if (QMessageBox::question(this, QStringLiteral("Write to config"),
                              QStringLiteral("Change these values in<br><tt>%1</tt>?<ul>%2</ul>A backup of the file is kept next to it.")
                                  .arg(edit.file.toHtmlEscaped(), changes))
        != QMessageBox::Yes) {
        return;
    }
    QString backup;
    if (!commitConfigEdit(edit, &backup, &error)) {
        QMessageBox::warning(this, QStringLiteral("Write to config"), error);
        return;
    }
    // Read back through PipeWire's own parser to make sure the file is still valid.
    const QMap<QString, double> check = configuredValues(*c, &error);
    bool ok = !check.isEmpty();
    for (auto it = values.cbegin(); ok && it != values.cend(); ++it) {
        ok = std::abs(check.value(it.key(), 1e9) - it.value()) < 1e-4;
    }
    if (!ok) {
        QMessageBox::warning(this, QStringLiteral("Write to config"),
                             QStringLiteral("The file was written, but reading it back gave different values (%1). The previous "
                                            "version is in %2.")
                                 .arg(error.isEmpty() ? QStringLiteral("check the file") : error, backup));
        return;
    }
    QMessageBox::information(this, QStringLiteral("Write to config"),
                             QStringLiteral("Saved to %1 (backup: %2). The values are already active and will be used at every start "
                                            "of the filter chain.")
                                 .arg(edit.file, QFileInfo(backup).fileName()));
}

void TunerWindow::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    Q_EMIT visibilityChanged(true);
}

void TunerWindow::hideEvent(QHideEvent *e)
{
    QWidget::hideEvent(e);
    Q_EMIT visibilityChanged(false);
}

bool TunerWindow::speaking() const
{
    return m_speaking;
}

void TunerWindow::clearLive()
{
    m_inMeter->setLevels(qQNaN(), qQNaN());
    m_outMeter->setLevels(qQNaN(), qQNaN());
    m_stageBar->setCounts({});
    m_inLabel->clear();
    m_outLabel->clear();
    m_stageLabel->clear();
    for (const Row &r : std::as_const(m_rows)) {
        if (r.marker) {
            r.marker->setMarker(qQNaN());
        }
        QFont f = r.label->font();
        f.setBold(false);
        r.label->setFont(f);
    }
    m_last = DfMetrics();
    m_liveInfo->setText(m_metrics->isActive()
                            ? QStringLiteral("No live values. They need the plugin 0.5.7-3 or newer built with D-Bus, and "
                                             "something recording from the filter (it only runs then).")
                            : QString());
}

void TunerWindow::onMetrics(const DfInstance &instance, const DfMetrics &m)
{
    const DfChain *c = current();
    if (!c || c->pid == 0 || m_metrics->instanceFor(c->pid, c->channels) == nullptr
        || m_metrics->instanceFor(c->pid, c->channels)->service != instance.service) {
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_lastMetricsMs = now;
    m_last = m;
    if (m.speech()) {
        m_lastSpeechMs = now;
        if (!m_speaking) {
            m_speaking = true;
            Q_EMIT speakingChanged(true);
        }
    }
    if (!isVisible()) {
        return;
    }
    m_inMeter->setLevels(m.inRms, m.inPeak);
    m_outMeter->setLevels(m.outRms, m.outPeak);
    m_inLabel->setText(QStringLiteral("%1 / %2 dBFS").arg(dbText(m.inRms), dbText(m.inPeak)));
    m_outLabel->setText(QStringLiteral("%1 / %2 dBFS").arg(dbText(m.outRms), dbText(m.outPeak)));
    m_stageBar->setCounts(m.stages);
    const int stage = m.dominantStage();
    m_stageLabel->setText(stageText(stage));
    const QString deciding = decidingPort(stage);
    for (const Row &r : std::as_const(m_rows)) {
        if (r.marker) {
            r.marker->setMarker(std::isnan(m.lsnr) ? qQNaN() : (m.lsnr - r.info->min) / r.info->step);
        }
        QFont f = r.label->font();
        f.setBold(r.info->port == deciding);
        r.label->setFont(f);
    }
    QString info = std::isnan(m.lsnr) ? QStringLiteral("SNR: -") : QStringLiteral("Estimated SNR: %1 dB").arg(m.lsnr, 0, 'f', 0);
    if (m.inRms > -119. && m.outRms > -119.) {
        info += QStringLiteral(" · reduction %1 dB").arg(m.inRms - m.outRms, 0, 'f', 0);
    }
    info += QStringLiteral(" · CPU %1 ms per 10 ms (max %2)").arg(m.procAvg, 0, 'f', 1).arg(m.procMax, 0, 'f', 1);
    if (m.underruns || m.dropped) {
        info += QStringLiteral(" · <b>underruns %1 samples, dropped %2 frames</b>").arg(m.underruns).arg(m.dropped);
    }
    m_liveInfo->setText(info);
}

QString TunerWindow::liveText() const
{
    if (m_last.frames == 0) {
        return QString();
    }
    QString t = stageText(m_last.dominantStage());
    if (!std::isnan(m_last.lsnr)) {
        t += QStringLiteral(", SNR %1 dB").arg(m_last.lsnr, 0, 'f', 0);
    }
    return t;
}

QString TunerWindow::statusText() const
{
    if (m_chains.isEmpty()) {
        return QStringLiteral("No DeepFilter filter chain running");
    }
    QStringList lines;
    for (const DfChain &c : m_chains) {
        const double att = c.values.value(kAttenLimPort, 100.);
        QString line = att <= 0. ? QStringLiteral("%1: bypassed").arg(c.description)
                                 : QStringLiteral("%1: noise reduction up to %2 dB").arg(c.description).arg(att, 0, 'f', 0);
        const QString preset = Presets::matching(c.values);
        if (!preset.isEmpty()) {
            line += QStringLiteral(" (preset \"%1\")").arg(preset);
        }
        lines << line;
    }
    return lines.join(QStringLiteral("<br>"));
}
