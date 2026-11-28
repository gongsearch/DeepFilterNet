// Tests of the filter-chain config editor on typical files.
#include "../src/configwriter.h"

#include <QTest>

class ConfigWriterTest : public QObject
{
    Q_OBJECT
private:
    static QMap<QString, double> all(double att)
    {
        return {{QStringLiteral("Attenuation Limit (dB)"), att},
                {QStringLiteral("Post Filter Beta"), 0.015},
                {QStringLiteral("Min processing threshold (dB)"), -12},
                {QStringLiteral("Max ERB processing threshold (dB)"), 28},
                {QStringLiteral("Max DF processing threshold (dB)"), 18},
                {QStringLiteral("Min Processing Buffer (frames)"), 2}};
    }
    // Applies the edit, then edits again: the second pass must read the new values back.
    static QString roundTrip(const QString &in, const QString &node, const QString &prefix, double att)
    {
        QString t = in;
        QMap<QString, double> before;
        if (!editConfigText(&t, node, prefix, all(att), &before)) {
            return QString();
        }
        QString t2 = t;
        QMap<QString, double> readBack;
        if (!editConfigText(&t2, node, prefix, all(att), &readBack) || t2 != t) {
            return QString();
        }
        const QMap<QString, double> expected = all(att);
        for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
            if (!qFuzzyCompare(readBack.value(it.key(), 1e9) + 1000, it.value() + 1000)) {
                return QString();
            }
        }
        return t;
    }

private Q_SLOTS:
    void replacesValuesKeepsComments()
    {
        const QString in = QStringLiteral(R"CFG(context.modules = [
    { name = libpipewire-module-filter-chain
        args = {
            node.description = "Denoise"
            filter.graph = {
                nodes = [
                    {
                        type   = ladspa
                        name   = "DeepFilter_Mono"
#                        plugin = /old/path/libdeep_filter_ladspa.so
                        plugin = /home/x/.local/lib/ladspa/libdeep_filter_ladspa.so
                        label  = deep_filter_mono
                        control = {
                            # "Attenuation Limit (dB)" = 10   (old value, a comment)
                            "Attenuation Limit (dB)" = 70
                            "Post Filter Beta" = 0.02
                            "Min processing threshold (dB)" = -10
                            "Max ERB processing threshold (dB)" = 30
                            "Max DF processing threshold (dB)" = 20
                            # 2 frames: comment with { braces }
                            "Min Processing Buffer (frames)" = 1
                        }
                    }
                    { type = builtin name = hp label = bq_highpass control = { "Freq" = 90 } }
                ]
            }
            capture.props = { node.name = "deepfilter_mono_input" }
            playback.props = { node.name = "deepfilter_mono_output" }
        }
    }
]
)CFG");
        const QString out = roundTrip(in, QStringLiteral("deepfilter_mono_input"), QStringLiteral("DeepFilter_Mono"), 85);
        QVERIFY(!out.isEmpty());
        QVERIFY(out.contains(QStringLiteral("# \"Attenuation Limit (dB)\" = 10   (old value, a comment)")));
        QVERIFY(out.contains(QStringLiteral("\"Attenuation Limit (dB)\" = 85\n")));
        QVERIFY(out.contains(QStringLiteral("\"Post Filter Beta\" = 0.015\n")));
        QVERIFY(out.contains(QStringLiteral("\"Min Processing Buffer (frames)\" = 2\n")));
        QVERIFY(out.contains(QStringLiteral("# 2 frames: comment with { braces }")));
        QVERIFY(out.contains(QStringLiteral("\"Freq\" = 90")));
        // Only the numbers changed: same number of lines.
        QCOMPARE(out.count(QLatin1Char('\n')), in.count(QLatin1Char('\n')));
    }

    void addsMissingPortsAndControlBlock()
    {
        const QString stereo = QStringLiteral(R"CFG(context.modules = [
{   name = libpipewire-module-filter-chain
    args = {
        filter.graph = {
            nodes = [
                {
                    type   = ladspa
                    name   = "DeepFilter Stereo"
                    plugin = /usr/lib/ladspa/libdeep_filter_ladspa.so
                    label  = deep_filter_stereo
                    control = {
                        "Attenuation Limit (dB)" 100
                    }
                }
            ]
        }
        capture.props = { node.name = "deep_filter_stereo_input" media.class = Audio/Sink }
    }
}
]
)CFG");
        const QString out = roundTrip(stereo, QStringLiteral("deep_filter_stereo_input"), QStringLiteral("DeepFilter Stereo"), 60);
        QVERIFY(!out.isEmpty());
        QVERIFY(out.contains(QStringLiteral("\"Attenuation Limit (dB)\" 60\n")));
        QVERIFY(out.contains(QStringLiteral("                        \"Post Filter Beta\" = 0.015\n")));

        const QString noControl = QStringLiteral(R"CFG(context.modules = [ { name = libpipewire-module-filter-chain args = {
    filter.graph = { nodes = [
        {
            type = ladspa
            name = df
            label = deep_filter_mono
            plugin = libdeep_filter_ladspa
        }
    ] }
    capture.props = { node.name = "x_in" }
} } ]
)CFG");
        const QString out2 = roundTrip(noControl, QStringLiteral("x_in"), QStringLiteral("df"), 50);
        QVERIFY(!out2.isEmpty());
        QVERIFY(out2.contains(QStringLiteral("control = {")));
    }

    void rejectsOtherFiles()
    {
        QString other = QStringLiteral("context.modules = [ { name = libpipewire-module-filter-chain args = { filter.graph = { nodes = [ { "
                                       "type = ladspa name = rnnoise label = noise_suppressor_mono control = { \"VAD Threshold (%)\" = 50 } } ] } "
                                       "capture.props = { node.name = \"rnnoise_in\" } } } ]");
        QMap<QString, double> before;
        QVERIFY(!editConfigText(&other, QStringLiteral("deepfilter_mono_input"), QStringLiteral("DeepFilter_Mono"), all(1), &before));
        // The DeepFilter node only in a comment does not count.
        QString commented = QStringLiteral("capture.props = { node.name = \"in\" }\n# { name = \"DeepFilter_Mono\" label = deep_filter_mono control = { } }\n");
        QVERIFY(!editConfigText(&commented, QStringLiteral("in"), QStringLiteral("DeepFilter_Mono"), all(1), &before));
    }
};

QTEST_GUILESS_MAIN(ConfigWriterTest)
#include "configwriter_test.moc"
