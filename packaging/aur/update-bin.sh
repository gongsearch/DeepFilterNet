#!/bin/sh
# Usage: packaging/aur/update-bin.sh ladspa-vX.Y.Z-N
# Points deepfilternet-ladspa-bin to a release of this fork: sets _tag, resets pkgrel, takes the
# checksums from the release's SHA256SUMS and the GitHub asset digests, regenerates .SRCINFO.
set -eu
tag="$1"
repo=gongsearch/DeepFilterNet
dir="$(dirname "$0")/deepfilternet-ladspa-bin"
ver="${tag#ladspa-v}"
sums="$(gh release download "$tag" -R "$repo" -p SHA256SUMS -O -)"
sum() { printf '%s\n' "$sums" | awk -v f="$1" '$2 == f { print $1 }'; }
digest() { gh release view "$tag" -R "$repo" --json assets --jq ".assets[] | select(.name == \"$1\") | .digest | ltrimstr(\"sha256:\")"; }
x86=$(sum "libdeep_filter_ladspa-$ver-dfn3-x86_64-unknown-linux-gnu.so")
a64=$(sum "libdeep_filter_ladspa-$ver-dfn3-aarch64-unknown-linux-gnu.so")
arm=$(sum "libdeep_filter_ladspa-$ver-dfn3-armv7-unknown-linux-gnueabihf.so")
[ -n "$x86" ] && [ -n "$a64" ] && [ -n "$arm" ] || { echo "plugin checksums missing in SHA256SUMS of $tag" >&2; exit 1; }
mono=$(digest deepfilter-mono-source.conf); stereo=$(digest deepfilter-stereo-sink.conf)
mit=$(digest LICENSE-MIT); apache=$(digest LICENSE-APACHE)
python3 - "$dir/PKGBUILD" "$tag" "$mono" "$stereo" "$mit" "$apache" "$x86" "$a64" "$arm" <<'PY'
import re, sys
p, tag, mono, stereo, mit, apache, x86, a64, arm = sys.argv[1:]
s = open(p).read()
s = re.sub(r"^_tag=.*$", f"_tag={tag}", s, flags=re.M)
s = re.sub(r"^pkgrel=.*$", "pkgrel=1", s, flags=re.M)
s = re.sub(r"^sha256sums=\(.*?\)$", "sha256sums=(" + "\n            ".join(f"'{h}'" for h in (mono, stereo, mit, apache)) + ")", s, flags=re.M | re.S)
for a, h in (("x86_64", x86), ("aarch64", a64), ("armv7h", arm)):
    s = re.sub(rf"^sha256sums_{a}=\(.*?\)$", f"sha256sums_{a}=('{h}')", s, flags=re.M)
open(p, "w").write(s)
PY
(cd "$dir" && makepkg --printsrcinfo > .SRCINFO)
echo "updated $dir to $tag - test with: (cd $dir && makepkg -f)"
