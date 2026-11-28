# DeepFilter Tray

A small KDE Plasma system tray app to live-tune the DeepFilter LADSPA plugin while it runs in a
PipeWire filter chain (for example the virtual noise-free microphone from
[`deepfilter-mono-source.conf`](../ladspa/filter-chain-configs/deepfilter-mono-source.conf)).

- Finds every running filter chain that contains the DeepFilter plugin (mono source, stereo sink,
  several at once) and follows restarts of the filter chain.
- Sliders for all plugin controls: noise reduction limit, post filter, the three SNR thresholds
  and the output reserve (with the resulting latency). Changes apply immediately.
- Bypass switch (attenuation 0 dB) in the window and in the tray menu.
- **From config** sets all controls back to the values in the filter-chain configuration: the app
  asks the filter-chain process for its config name (`config.name`, e.g. `filter-chain.conf`) and
  reads the merged configuration including drop-ins with `pw-config`. Controls the configuration
  doesn't set get the plugin default. **Plugin defaults** sets the plugin's built-in defaults.
- **Save** remembers the values per filter; with *Apply saved values when the filter starts* they
  are applied every time the filter chain (re)starts while the app runs. Without it, the values in
  the filter-chain configuration stay in charge.
- *Start at login* in the tray menu.

The values are set the same way as with
`pw-cli set-param <node> Props '{ params = [ "DeepFilter_Mono:Attenuation Limit (dB)" 70 ] }'`.
They are not written to the filter-chain configuration file; save them in the app or copy them
into your configuration.

Command line (no tray, for scripts):

```sh
deepfilter-tray --list                                   # running instances and their values
deepfilter-tray --set "Attenuation Limit (dB)=60"        # set on every running instance
deepfilter-tray --from-config                            # back to the configured values
```

EasyEffects hosts the plugin itself, not as a PipeWire filter chain; use its own controls there.

## Build

Needs Qt 6, KDE Frameworks 6 (KStatusNotifierItem, extra-cmake-modules) and libpipewire 0.3.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=~/.local
cmake --build build
cmake --install build
```

Arch Linux: `packaging/aur/deepfilter-tray-git` in the repository root.
