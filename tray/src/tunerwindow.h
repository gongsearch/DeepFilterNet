#pragma once

#include "pwcontrol.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;
struct ControlInfo;

class TunerWindow : public QWidget
{
    Q_OBJECT
public:
    explicit TunerWindow(PwControl *pw, QWidget *parent = nullptr);

    bool hasChains() const { return !m_chains.isEmpty(); }
    QString statusText() const;
    bool bypassed() const;
    void setBypassed(bool on);
    QString currentPreset() const; // preset matching the current values, or ""
    void applyPreset(const QString &name);

Q_SIGNALS:
    void statusChanged();

private:
    struct Row {
        const ControlInfo *info;
        QSlider *slider;
        QDoubleSpinBox *spin;
    };

    void onChainChanged(const DfChain &chain);
    void onChainRemoved(quint32 nodeId, const QString &prefix);
    void rebuildChainCombo();
    void rebuildPresetCombos();
    const DfChain *current() const;
    DfChain *current();
    void showValues();
    void userChanged(const QString &port, double value);
    void setValues(const QMap<QString, double> &values);
    void flush();
    void applyDefaults();
    void applyConfigured();
    void savePresetAs();
    void deletePreset();
    void writeToConfig();

    PwControl *m_pw;
    QList<DfChain> m_chains;
    QString m_currentKey;
    QHash<QString, QMap<QString, double>> m_pending; // chain key -> values not sent yet
    QHash<QString, double> m_bypassRestore;          // chain key -> attenuation before bypass
    QTimer *m_sendTimer;

    QComboBox *m_chainCombo;
    QLabel *m_chainLabel;
    QComboBox *m_presetCombo;
    QPushButton *m_deletePreset;
    QLabel *m_emptyLabel;
    QWidget *m_controlsBox;
    QList<Row> m_rows;
    QLabel *m_latencyLabel;
    QCheckBox *m_bypass;
    QComboBox *m_startCombo;
    QPushButton *m_writeConfig;
    bool m_updating = false;
};
