#include "controls.h"

const QList<ControlInfo> &deepFilterControls()
{
    static const QList<ControlInfo> controls = {
        {kAttenLimPort,
         QStringLiteral("Noise reduction limit (dB)"),
         QStringLiteral("How much noise is removed at most. 100 = as much as possible, 0 = none "
                        "(bypass). 60-80 dB keeps speech natural while removing most noise."),
         0., 100., 1., 0, 100.},
        {QStringLiteral("Post Filter Beta"),
         QStringLiteral("Post filter"),
         QStringLiteral("Extra suppression of residual noise in very noisy frames. 0 = off; "
                        "0.02 is a good start, higher values can sound thinner."),
         0., 0.05, 0.001, 3, 0.},
        {QStringLiteral("Min processing threshold (dB)"),
         QStringLiteral("Noise-only threshold (dB)"),
         QStringLiteral("Frames with an estimated SNR below this are treated as pure noise and "
                        "silenced. Lower = fewer frames silenced."),
         -15., 35., 1., 0, -15.},
        {QStringLiteral("Max ERB processing threshold (dB)"),
         QStringLiteral("Clean speech threshold (dB)"),
         QStringLiteral("Frames with an estimated SNR above this are considered clean and passed "
                        "through unprocessed. Lower = less processing of clear speech."),
         -15., 35., 1., 0, 35.},
        {QStringLiteral("Max DF processing threshold (dB)"),
         QStringLiteral("Deep filter threshold (dB)"),
         QStringLiteral("Above this SNR only the first (ERB) stage runs and the deep filter "
                        "stage is skipped. Lower = cheaper, slightly less fine detail."),
         -15., 35., 1., 0, 35.},
        {kMinBufferPort,
         QStringLiteral("Output reserve (frames)"),
         QStringLiteral("Frames of 10 ms kept in reserve against processing hiccups. "
                        "Latency = (1 + frames) x 10 ms plus the model lookahead. Raise it if "
                        "you hear clicks (output underruns)."),
         0., 10., 1., 0, 1.},
    };
    return controls;
}

const ControlInfo *findControl(const QString &port)
{
    for (const ControlInfo &c : deepFilterControls()) {
        if (c.port == port) {
            return &c;
        }
    }
    return nullptr;
}
