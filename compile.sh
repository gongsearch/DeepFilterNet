#!/bin/sh
# Usage: [MODEL=normal|ll] ./compile.sh [dev|release-ladspa]  (default: normal model, release-ladspa)
# dev:            target/debug/libdeep_filter_ladspa.so
# release-ladspa: target/release-ladspa/libdeep_filter_ladspa.so
# Built for this machine's CPU (target-cpu=native); the result may not run on other CPUs.
# 2026-11-28: a release build is also installed to ~/.local/lib/ladspa/ - the PipeWire filter chain
# (~/.config/pipewire/filter-chain.conf.d/denoise_deepfilter.conf) loads it from there, so a
# `cargo clean` / removed target/ no longer breaks the audio setup.
# MODEL: normal = DeepFilterNet3 (2 frames = 20 ms lookahead, ~40 % of the CPU time of ll),
#        ll     = DeepFilterNet3 low latency (no lookahead). Measured 2026-11-28: 1.0 vs 2.5 ms
#        CPU per 10 ms frame.
set -e
PROFILE="${1:-release-ladspa}"
case "${MODEL:-normal}" in
  normal) FEATURES="--no-default-features --features default-model,rtkit,dbus" ;;
  ll)     FEATURES="--features dbus" ;;
  *) echo "MODEL must be normal or ll" >&2; exit 1 ;;
esac
# shellcheck disable=SC2086
RUSTFLAGS="${RUSTFLAGS:+$RUSTFLAGS }-C target-cpu=native" \
  cargo build --profile "$PROFILE" -p deep-filter-ladspa $FEATURES
if [ "$PROFILE" = release-ladspa ]; then
  mkdir -p "$HOME/.local/lib/ladspa"
  install -m 755 target/release-ladspa/libdeep_filter_ladspa.so "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so.new"
  mv -f "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so.new" "$HOME/.local/lib/ladspa/libdeep_filter_ladspa.so"
  echo "installed (model ${MODEL:-normal}) to ~/.local/lib/ladspa/ - activate with: systemctl --user restart pipewire-filter-chain"
fi
