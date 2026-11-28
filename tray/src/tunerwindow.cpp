#include "tunerwindow.h"

#include "configvalues.h"
#include "controls.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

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
bool same(double a, double b)
{
    return std::abs(a - b) < 1e-6;
}
QString settingsGroup(const QString &key)
{
    // QSettings treats '/' as a group separator; keep the chain key in one level.
    return QStringLiteral("chains/") + QString(key).replace(QLatin1Char('/'), QLatin1Char('|'));
}
} // namespace

TunerWindow::TunerWindow(PwControl *pw, QWidget *parent)
    : QWidget(parent)
    , m_pw(pw)
    , m_sendTimer(new QTimer(this))
{
    setWindowTitle(QString()); // the application display name is shown by the window manager

    auto *layout = new QVBoxLayout(this);

    auto *chainRow = new QHBoxLayout;
    m_chainLabel = new QLabel(QStringLiteral("Filter:"));
    m_chainCombo = new QComboBox;
    chainRow->addWidget(m_chainLabel);
    chainRow->addWidget(m_chainCombo, 1);
    layout->addLayout(chainRow);

    m_emptyLabel = new QLabel(QStringLiteral(
        "No PipeWire filter chain with the DeepFilter plugin is running.\n"
        "Start it (e.g. systemctl --user start pipewire-filter-chain) and it appears here."));
    m_emptyLabel->setWordWrap(true);
    layout->addWidget(m_emptyLabel);

    m_controlsBox = new QWidget;
    auto *grid = new QGridLayout(m_controlsBox);
    grid->setContentsMargins(0, 0, 0, 0);
    int row = 0;
    for (const ControlInfo &c : deepFilterControls()) {
        auto *label = new QLabel(c.label);
        label->setToolTip(c.help);
        auto *slider = new QSlider(Qt::Horizontal);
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
        m_rows.append({&c, slider, spin});
        const QString port = c.port;
        connect(slider, &QSlider::valueChanged, this, [this, slider, spin, port](int s) {
            if (m_updating) {
                return;
            }
            const ControlInfo *info = findControl(port);
            const double v = fromSlider(*info, s);
            m_updating = true;
            spin->setValue(v);
            m_updating = false;
            userChanged(port, v);
            Q_UNUSED(slider)
        });
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, slider, port](double v) {
            if (m_updating) {
                return;
            }
            m_updating = true;
            slider->setValue(toSlider(*findControl(port), v));
            m_updating = false;
            userChanged(port, v);
        });
        ++row;
    }
    m_latencyLabel = new QLabel;
    m_latencyLabel->setEnabled(false);
    grid->addWidget(m_latencyLabel, row++, 1, 1, 2);
    layout->addWidget(m_controlsBox);

    m_bypass = new QCheckBox(QStringLiteral("Bypass (no noise reduction)"));
    connect(m_bypass, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_updating) {
            setBypassed(on);
        }
    });
    layout->addWidget(m_bypass);

    m_applyOnStart = new QCheckBox(QStringLiteral("Apply saved values when the filter starts"));
    m_applyOnStart->setToolTip(QStringLiteral(
        "Saved values override the ones in the filter-chain configuration each time the filter "
        "chain (re)starts while this app is running."));
    m_applyOnStart->setChecked(QSettings().value(QStringLiteral("applyOnStart"), true).toBool());
    connect(m_applyOnStart, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("applyOnStart"), on);
    });
    layout->addWidget(m_applyOnStart);

    auto *buttons = new QHBoxLayout;
    auto *configured = new QPushButton(QIcon::fromTheme(QStringLiteral("document-revert")), QStringLiteral("From config"));
    configured->setToolTip(QStringLiteral(
        "Set all controls to the values in the filter-chain configuration files (read now; controls "
        "the configuration doesn't set get the plugin default)."));
    auto *defaults = new QPushButton(QStringLiteral("Plugin defaults"));
    defaults->setToolTip(QStringLiteral("Set all controls to the plugin's built-in defaults."));
    m_revertButton = new QPushButton(QStringLiteral("Revert"));
    m_revertButton->setToolTip(QStringLiteral("Go back to the saved values."));
    m_saveButton = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), QStringLiteral("Save"));
    m_saveButton->setToolTip(QStringLiteral("Remember the current values for this filter."));
    auto *close = new QPushButton(QStringLiteral("Close"));
    buttons->addWidget(configured);
    buttons->addWidget(defaults);
    buttons->addStretch(1);
    buttons->addWidget(m_revertButton);
    buttons->addWidget(m_saveButton);
    buttons->addWidget(close);
    layout->addLayout(buttons);
    connect(configured, &QPushButton::clicked, this, &TunerWindow::applyConfigured);
    connect(defaults, &QPushButton::clicked, this, &TunerWindow::applyDefaults);
    connect(m_saveButton, &QPushButton::clicked, this, &TunerWindow::save);
    connect(m_revertButton, &QPushButton::clicked, this, &TunerWindow::revert);
    connect(close, &QPushButton::clicked, this, &QWidget::hide);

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

DfChain *TunerWindow::current()
{
    for (DfChain &c : m_chains) {
        if (c.key() == m_currentKey) {
            return &c;
        }
    }
    return nullptr;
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
    } else {
        // Keep values the user just changed but that were not echoed back yet.
        existing->values = chain.values;
        existing->description = chain.description;
        existing->nodeName = chain.nodeName;
    }
    if (isNew) {
        if (m_currentKey.isEmpty()) {
            m_currentKey = chain.key();
        }
        rebuildChainCombo();
        // Saved values are applied once per appearance of the filter (start / restart).
        const QMap<QString, double> saved = savedValues(chain.key());
        if (m_applyOnStart->isChecked() && !saved.isEmpty() && !m_autoApplied.value(chain.key())) {
            QMap<QString, double> diff;
            for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
                if (!chain.values.contains(it.key()) || !same(chain.values.value(it.key()), it.value())) {
                    diff.insert(it.key(), it.value());
                }
            }
            if (!diff.isEmpty()) {
                m_pw->setControls(chain.nodeId, chain.prefix, diff);
                for (auto it = diff.cbegin(); it != diff.cend(); ++it) {
                    existing->values.insert(it.key(), it.value());
                }
            }
        }
        m_autoApplied.insert(chain.key(), true);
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
            m_autoApplied.remove(m_chains[i].key());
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

void TunerWindow::showValues()
{
    DfChain *c = current();
    m_emptyLabel->setVisible(!c);
    m_controlsBox->setEnabled(c);
    m_bypass->setEnabled(c);
    if (c) {
        setWindowTitle(c->description);
    } else {
        setWindowTitle(QString());
    }
    m_updating = true;
    for (const Row &r : std::as_const(m_rows)) {
        if (r.slider->isSliderDown()) {
            continue; // don't fight the user's drag
        }
        double v = r.info->defaultValue;
        if (c) {
            v = m_pending.value(c->key()).value(r.info->port, c->values.value(r.info->port, v));
        }
        r.slider->setValue(toSlider(*r.info, v));
        r.spin->setValue(v);
    }
    const double frames = c ? c->values.value(kMinBufferPort, 1.) : 1.;
    m_latencyLabel->setText(QStringLiteral("Output latency: %1 ms + model lookahead").arg((1. + frames) * 10., 0, 'f', 0));
    m_bypass->setChecked(bypassed());
    m_updating = false;
    updateButtons();
}

void TunerWindow::userChanged(const QString &port, double value)
{
    DfChain *c = current();
    if (!c) {
        return;
    }
    m_pending[c->key()].insert(port, value);
    c->values.insert(port, value);
    if (port == kAttenLimPort) {
        m_updating = true;
        m_bypass->setChecked(bypassed());
        m_updating = false;
    }
    if (port == kMinBufferPort) {
        m_latencyLabel->setText(QStringLiteral("Output latency: %1 ms + model lookahead").arg((1. + value) * 10., 0, 'f', 0));
    }
    if (!m_sendTimer->isActive()) {
        m_sendTimer->start();
    }
    updateButtons();
    Q_EMIT statusChanged();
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
    for (const DfChain &c : m_chains) {
        if (c.key() == m_currentKey) {
            return c.values.value(kAttenLimPort, 100.) <= 0.;
        }
    }
    return false;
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
        v = m_bypassRestore.value(c->key(), savedValues(c->key()).value(kAttenLimPort, 100.));
        if (v <= 0.) {
            v = 100.;
        }
    }
    userChanged(kAttenLimPort, v);
    showValues();
}

void TunerWindow::applyDefaults()
{
    for (const ControlInfo &ci : deepFilterControls()) {
        userChanged(ci.port, ci.defaultValue);
    }
    showValues();
}

void TunerWindow::applyConfigured()
{
    DfChain *c = current();
    if (!c) {
        return;
    }
    QString error;
    const QMap<QString, double> values = configuredValues(*c, &error);
    if (values.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("DeepFilter Tray"), QStringLiteral("Cannot read the configured values:\n") + error);
        return;
    }
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        userChanged(it.key(), it.value());
    }
    showValues();
}

QMap<QString, double> TunerWindow::savedValues(const QString &key) const
{
    QSettings s;
    s.beginGroup(settingsGroup(key));
    QMap<QString, double> values;
    for (const ControlInfo &ci : deepFilterControls()) {
        // Port names contain '/' and spaces; store them under an index-free safe key.
        const QString k = QString(ci.port).replace(QLatin1Char('/'), QLatin1Char('|'));
        if (s.contains(k)) {
            values.insert(ci.port, s.value(k).toDouble());
        }
    }
    return values;
}

void TunerWindow::save()
{
    DfChain *c = current();
    if (!c) {
        return;
    }
    QSettings s;
    s.beginGroup(settingsGroup(c->key()));
    for (const ControlInfo &ci : deepFilterControls()) {
        if (c->values.contains(ci.port)) {
            s.setValue(QString(ci.port).replace(QLatin1Char('/'), QLatin1Char('|')), c->values.value(ci.port));
        }
    }
    updateButtons();
}

void TunerWindow::revert()
{
    DfChain *c = current();
    if (!c) {
        return;
    }
    const QMap<QString, double> saved = savedValues(c->key());
    for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
        userChanged(it.key(), it.value());
    }
    showValues();
}

void TunerWindow::updateButtons()
{
    DfChain *c = current();
    bool dirty = false;
    QMap<QString, double> saved;
    if (c) {
        saved = savedValues(c->key());
        for (const ControlInfo &ci : deepFilterControls()) {
            if (c->values.contains(ci.port)
                && (!saved.contains(ci.port) || !same(saved.value(ci.port), c->values.value(ci.port)))) {
                dirty = true;
            }
        }
    }
    m_saveButton->setEnabled(c && dirty);
    m_revertButton->setEnabled(c && dirty && !saved.isEmpty());
}

QString TunerWindow::statusText() const
{
    if (m_chains.isEmpty()) {
        return QStringLiteral("No DeepFilter filter chain running");
    }
    QStringList lines;
    for (const DfChain &c : m_chains) {
        const double att = c.values.value(kAttenLimPort, 100.);
        lines << (att <= 0. ? QStringLiteral("%1: bypassed").arg(c.description)
                            : QStringLiteral("%1: noise reduction up to %2 dB").arg(c.description).arg(att, 0, 'f', 0));
    }
    return lines.join(QStringLiteral("<br>"));
}
