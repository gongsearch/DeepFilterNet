Prebuilt DeepFilterNet LADSPA plugin for PipeWire (noise suppression for your microphone), built
from [gongsearch/DeepFilterNet](https://github.com/gongsearch/DeepFilterNet), a fork of
[Rikorose/DeepFilterNet](https://github.com/Rikorose/DeepFilterNet).

## Which file?

| File | Model | CPU per 10 ms frame* | Extra latency |
|---|---|---|---|
| `…-dfn3-<platform>.so` | DeepFilterNet3 (**recommended**) | ~1.0 ms | 20 ms (2 frames lookahead) |
| `…-dfn3-ll-<platform>.so` | DeepFilterNet3 low latency | ~2.5 ms | none |

\* measured on one core of a Ryzen 7 PRO 4750G. For calls (Teams, Zoom, Discord, …) the extra 20 ms
are not noticeable; use the low latency model only if you monitor your own voice in real time.

Platforms: `x86_64-unknown-linux-gnu` (PCs), `aarch64-unknown-linux-gnu` (64-bit ARM, e.g.
Raspberry Pi 4/5 with a 64-bit OS), `armv7-unknown-linux-gnueabihf` (32-bit ARM). The binaries are
portable (no CPU-specific build flags); verify downloads with `sha256sum -c SHA256SUMS`.

## Installation

1. Copy the plugin to a stable location, e.g.
   ```sh
   mkdir -p ~/.local/lib/ladspa
   cp libdeep_filter_ladspa-@VERSION@-dfn3-x86_64-unknown-linux-gnu.so ~/.local/lib/ladspa/libdeep_filter_ladspa.so
   ```
2. Copy `deepfilter-mono-source.conf` (microphone) to `~/.config/pipewire/filter-chain.conf.d/` and
   set the `plugin =` line to the **absolute** path, e.g.
   `plugin = /home/<you>/.local/lib/ladspa/libdeep_filter_ladspa.so` (no `~` or `$HOME`).
3. Start the filter chain: `pipewire -c filter-chain.conf` (or as a systemd user service).
4. Select "DeepFilter Noise Canceling Source" as the microphone in your application.

## New in this release

- Digital silence (e.g. a muted microphone) is handled as intended: after 5 silent frames the
  network is skipped until a signal comes back (saves CPU), and a silent frequency bin can no longer
  turn the output into NaN after long silence (upstream issue #713). Audio without digital silence
  gives bit-identical output.
- [DeepFilter Tray](https://github.com/gongsearch/DeepFilterNet/tree/main/tray): a KDE Plasma tray
  app to tune the plugin live in a running filter chain, with named presets, "From config" and
  "Write to config". It is built from source (Qt 6 / KDE Frameworks 6 / libpipewire, see its README)
  and is not part of the release files.
- Arch Linux PKGBUILDs in
  [`packaging/aur/`](https://github.com/gongsearch/DeepFilterNet/tree/main/packaging/aur):
  `deepfilternet-ladspa-bin` (these release files), `deepfilternet-ladspa-git`,
  `deepfilter-tray-git`.
- Release builds use `codegen-units = 1`.

## Changes compared to upstream 0.5.6

- LADSPA plugin rewritten for real-time use: no memory allocation, blocking or logging on the
  audio thread (also not when controls change), processing on a separate worker thread with
  SCHED_FIFO priority (falls back to RTKit), clean shutdown when the host unloads the plugin, audio
  is passed through instead of crashing on an unsupported sample rate or a worker failure.
- `Min Processing Buffer (frames)` now sets the output reserve deterministically: latency =
  (1 + frames) × 10 ms (plus the model's lookahead); output underruns and overloads are logged (at
  most once per second).
- Choice of the embedded model at build time (normal DFN3 or low latency).
- libDF: no per-frame allocations in the inference path, FFT buffers are reused, the post filter
  also processes the last frequency bin, clipping warnings are rate-limited, digital silence skips
  the network and can't produce NaN.
- Dependencies updated (tract 0.23, ndarray 0.17, zbus 6, …).

Code and model weights are dual-licensed under MIT or Apache-2.0 (see `LICENSE-MIT`,
`LICENSE-APACHE`).
