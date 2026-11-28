# DeepFilterNet LADSPA Plugin

The LADSPA plugin embeds one model, chosen at build time: DeepFilterNet3 (default of `./compile.sh` and of this fork's releases, 2 frames = 20 ms lookahead, ~40 % of the CPU time of the low latency model) or the low latency model without lookahead (`MODEL=ll ./compile.sh`, Cargo feature `default-model-ll`). The minimum latency is 20 ms (STFT processing) plus the model's lookahead and additional latency depending on your LADSPA host such as Pipewire.

## Installation

Prebuilt plugins of this fork (Linux x86_64 / aarch64 / armv7, normal and low latency model) are on the
[releases page of gongsearch/DeepFilterNet](https://github.com/gongsearch/DeepFilterNet/releases)
(look for `libdeep_filter_ladspa`, releases tagged `ladspa-v*`); the release notes explain which file to pick.
Upstream builds: [Rikorose/DeepFilterNet releases](https://github.com/Rikorose/DeepFilterNet/releases).

To build it yourself for your own CPU: `./compile.sh` in the repository root (installs to `~/.local/lib/ladspa/`).

Or you can manually build the plugin via:

```bash
cargo build --release -p deep-filter-ladspa
ls target/release/libdeep_filter_ladspa* # here should be the compiled plugin
```

## Pipewire filter-chain source

You can use Pipewire to create a virtual microphone that suppresses noise. You may use it for any
type of application that accesses your microphone, such as VoIP applications like Zoom or Discord.

Follow the instructions in the [configuration file](filter-chain-configs/deepfilter-mono-source.conf).

To run the filter-chain module use:

```bash
pipewire -c filter-chain.conf # <- After setting up your filter chain config!
```
To debug you may increase the log level via:
```bash
RUST_LOG=DEBUG pipewire -c filter-chain.conf
```

## Pipewire filter-chain sink

You can use Pipewire to create a virtual output that suppresses noise comming from an application.
You may use it for any type of application that produces audio such as a browser, video player, VoIP
application. The output will only contain speech and suppress most of the noise.

Follow the instructions in the [configuration file](filter-chain-configs/deepfilter-stereo-sink.conf).

More information about Pipewire filter chain can be found in the [Pipewire wiki](https://gitlab.freedesktop.org/pipewire/pipewire/-/wikis/Filter-Chain).


## D-Bus

Built with the Cargo feature `dbus` (as in this fork's releases and `./compile.sh`), the plugin
offers two D-Bus interfaces on the session bus:

- **Controls** (one instance per session, the first one that gets the name):
  `org.deepfilter.DeepFilterLadspa` at `/org/deepfilter/DeepFilterLadspa` with the methods
  `AttenLim(u)`, `PfBeta(d)`, `MinProcessingThresh(i)`, `MaxErbThresh(i)`, `MaxDfThresh(i)`.
- **Live metrics** (every instance): the name `org.deepfilter.DeepFilterLadspa.Instance.I<pid>_<id>`,
  object `/org/deepfilter/DeepFilterLadspa/Instance`, interface
  `org.deepfilter.DeepFilterLadspa.Instance`:
  - properties `Pid` (u, the host process), `Channels` (u), `Id` (s), `Model` (s);
  - method `Watch(u seconds)`: collect metrics for the next seconds (at most 60). Call it again to
    keep them coming. Without a lease nothing is collected.
  - signal `Metrics`, 10 times per second while watched:
    `(u frames, au frames_per_stage, d snr_db, d in_peak_dbfs, d in_rms_dbfs, d out_peak_dbfs,
    d out_rms_dbfs, d proc_ms_avg, d proc_ms_max, u underrun_samples, u dropped_frames)`.
    The stages are `[silence, bypass, noise only, clean speech, ERB only, ERB + deep filter]`;
    `snr_db` is the model's SNR estimate, NaN if the network did not run.

  The audio thread is not involved. The worker thread adds about 2 µs per 10 ms frame while
  watched, and hands a summary every 100 ms to a separate D-Bus thread through a bounded,
  non-blocking channel; if that thread falls behind, summaries are dropped and the audio is not
  affected.

  ```sh
  busctl --user list | grep DeepFilterLadspa.Instance
  busctl --user call <name> /org/deepfilter/DeepFilterLadspa/Instance \
      org.deepfilter.DeepFilterLadspa.Instance Watch u 5
  dbus-monitor "type='signal',interface='org.deepfilter.DeepFilterLadspa.Instance'"
  ```

[DeepFilter Tray](../tray/README.md) uses both: the controls through PipeWire, the metrics for its
live view and speech indicator.
