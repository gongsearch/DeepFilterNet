#!/bin/sh
# Usage: ./compile.sh [dev|release-ladspa]  (default: release-ladspa)
# dev:            target/debug/libdeep_filter_ladspa.so
# release-ladspa: target/release-ladspa/libdeep_filter_ladspa.so
cargo build --profile "${1:-release-ladspa}" -p deep-filter-ladspa --features dbus
