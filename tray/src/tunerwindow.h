#pragma once

#include "metricsclient.h"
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
class QGroupBox;
class LevelMeter;
class StageBar;
class MarkerSlider;
struct ControlInfo;

class TunerWindow : public QWidget
{
    Q_OBJECT
public:
    TunerWindow(PwControl *pw, MetricsClient *metrics, QWidget *parent = nullptr);

    bool hasChains() const { return !m_chains.isEmpty(); }
    QString statusText() const;
    bool bypassed() const;
    void setBypassed(bool on);
    QString currentPreset() const; // preset matching the current values, or ""
    void applyPreset(const QString &name);
    void preferFilter(const QString &nodeName); // show this filter when it appears

    // Speech seen in the current filter's live metrics within the last 400 ms.
    bool speaking() const;
    QString liveText() const; // one line for the tooltip, empty without live values

Q_SIGNALS:
    void statusChanged();
    void visibilityChanged(bool visible);
    void speakingChanged(bool speaking);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private:
    struct Row {
        const ControlInfo *info;
        QSlider *slider;
        QDoubleSpinBox *spin;
        QLabel *label;
        MarkerSlider *marker; // threshold sliders: shows the current SNR, else nullptr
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
    void onMetrics(const DfInstance &instance, const DfMetrics &m);
    void clearLive();

    PwControl *m_pw;
    MetricsClient *m_metrics;
    QGroupBox *m_liveBox;
    LevelMeter *m_inMeter;
    LevelMeter *m_outMeter;
    QLabel *m_inLabel;
    QLabel *m_outLabel;
    StageBar *m_stageBar;
    QLabel *m_stageLabel;
    QLabel *m_liveInfo;
    QTimer *m_staleTimer;
    qint64 m_lastMetricsMs = 0;
    qint64 m_lastSpeechMs = 0;
    bool m_speaking = false;
    DfMetrics m_last;
    QList<DfChain> m_chains;
    QString m_currentKey;
    QString m_preferredNode;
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
