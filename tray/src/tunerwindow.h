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
    DfChain *current();
    void showValues();
    void userChanged(const QString &port, double value);
    void flush();
    void applyDefaults();
    void applyConfigured();
    void save();
    void revert();
    QMap<QString, double> savedValues(const QString &key) const;
    void updateButtons();

    PwControl *m_pw;
    QList<DfChain> m_chains;
    QString m_currentKey;
    QHash<QString, QMap<QString, double>> m_pending; // chain key -> values not sent yet
    QHash<QString, double> m_bypassRestore;          // chain key -> attenuation before bypass
    QHash<QString, bool> m_autoApplied;              // chain key -> saved values applied once
    QTimer *m_sendTimer;

    QComboBox *m_chainCombo;
    QLabel *m_chainLabel;
    QLabel *m_emptyLabel;
    QWidget *m_controlsBox;
    QList<Row> m_rows;
    QLabel *m_latencyLabel;
    QCheckBox *m_bypass;
    QCheckBox *m_applyOnStart;
    QPushButton *m_saveButton;
    QPushButton *m_revertButton;
    bool m_updating = false;
};
