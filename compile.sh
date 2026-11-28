#!/bin/sh
# Usage: ./compile.sh [dev|release-ladspa]  (default: release-ladspa)
# dev:            target/debug/libdeep_filter_ladspa.so
# release-ladspa: target/release-ladspa/libdeep_filter_ladspa.so
# Built for this machine's CPU (target-cpu=native); the result may not run on other CPUs.
# 2026-11-28: a release build is also installed to ~/.local/lib/ladspa/ - the PipeWire filter chain
# (~/.config/pipewire/filter-chain.conf.d/denoise_deepfilter.conf) loads it from there, so a
# `cargo clean` / removed target/ no longer breaks the audio setup.
set -e
PROFILE="${1:-release-ladspa}"
RUSTFLAGS="${RUSTFLAGS:+$RUSTFLAGS }-C target-cpu=native" \
  cargo build --profile "$PROFILE" -p deep-filter-ladspa --features dbus
if [ "$PROFILE" = release-ladspa ]; then
  mkdir -p "$HOME/.local/lib/ladspa"
  install -m 755 target/release-ladspa/libdeep_filter_ladspa.so "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so.new"
  mv -f "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so.new" "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so"
  echo "installed to ~/.local/lib/ladspa/ - activate with: systemctl --user restart pipewire-filter-chain"
fi
