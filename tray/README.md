# DeepFilter Tray

![DeepFilter Tray](screenshots/deepfilter-tray.png)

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
- **Presets**: save the current values under a name (*Save as...*) and apply them later from the
  drop-down list in the window or the *Presets* submenu of the tray icon. The list shows which
  preset matches the current values. Presets are shared by all filters and stored readable in
  `~/.config/deepfilter-tray/presets.json`.
- *When the filter starts*: per filter, either keep the values of the configuration file or apply
  a preset each time the filter chain (re)starts while the app runs.
- **Write to config...** writes the current values into the filter-chain configuration file that
  defines the filter (found with `pw-config paths`), so they are used at every start even without
  the app. Only the numbers in the `control = { ... }` block of the DeepFilter node change
  (missing controls are added); comments and formatting stay. It shows the changes first, keeps a
  backup (`<file>.bak-<date>-<time>`) and reads the file back through `pw-config` to check it.
  Files outside your home (e.g. `/usr/share/pipewire`) are not changed; copy the configuration to
  `~/.config/pipewire/filter-chain.conf.d/` first.
- **Live view** (plugin 0.5.7-3 or newer, built with D-Bus): input and output level of the plugin,
  the reduction, the model's estimated SNR (an orange marker under the three threshold sliders),
  what the plugin did in the last 100 ms (silence, noise only = muted, clean speech = passed,
  ERB stage only, ERB + deep filter) with the threshold that decided it in bold, the CPU time per
  frame and output underruns. So you can see whether a setting changes anything.
- **Speech indicator**: the tray icon's sparkle lights up while the estimated SNR shows speech
  (switch it off in the tray menu). Live values are only requested from the plugin while the
  window is open or the indicator is on; the plugin collects nothing otherwise.
- *Start at login* in the tray menu.

The values are set the same way as with
`pw-cli set-param <node> Props '{ params = [ "DeepFilter_Mono:Attenuation Limit (dB)" 70 ] }'`;
live changes last until the filter chain restarts, unless you write them to the configuration or
let the app apply a preset at start.

Command line (no tray, for scripts):

```sh
deepfilter-tray --list                                   # running instances and their values
deepfilter-tray --set "Attenuation Limit (dB)=60"        # set on every running instance
deepfilter-tray --from-config                            # back to the configured values
deepfilter-tray --presets                                # saved presets
deepfilter-tray --preset "Calls"                         # apply a preset
deepfilter-tray --preset "Calls" --write-config --dry-run  # show what would be written
deepfilter-tray --write-config                           # write the live values to the config file
deepfilter-tray --screenshot window.png                  # render the window (only the window) to a PNG
deepfilter-tray --filter deepfilter_mono_input            # open with this filter selected (node.name)
```

EasyEffects hosts the plugin itself, not as a PipeWire filter chain; use its own controls there.

## Build

Needs Qt 6 (Widgets, D-Bus, SVG), KDE Frameworks 6 (KStatusNotifierItem, extra-cmake-modules) and
libpipewire 0.3.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=~/.local
cmake --build build
cmake --install build
# tests of the config file editor: add -DBUILD_TESTING=ON, then ctest --test-dir build
```

Arch Linux: `packaging/aur/deepfilter-tray-git` in the repository root.
