#!/usr/bin/env bash
# Downloads an upstream mcut Chinese model crate and installs model.mcut for writ.recall.
# Upstream: https://crates.io/crates/mcut_zh_sm and https://crates.io/crates/mcut_zh
# License: MulanPSL-2.0 (see plugins/recall/NOTICE.md).
set -euo pipefail

variant="${1:-sm}"
case "$variant" in
  sm|compact) crate="mcut_zh_sm"; ver="0.1.0"; out_name="mcut_zh_sm.mcut"; sha="013c3edf6eff99d077b3aa91578834844547e407076e8af8ba76d3c3920cd0ac" ;;
  lg|large)   crate="mcut_zh";    ver="0.1.0"; out_name="mcut_zh.mcut";    sha="dae8a071749f22792488bb04a6cf2919c59a784921a51946fde6685007795532" ;;
  *) echo "usage: $0 [sm|lg]" >&2; exit 2 ;;
esac

target_dir="${WRIT_MODEL_DIR:-${HOME}/.writ/models}"
mkdir -p "$target_dir"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/writ-mcut.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT

curl -fsSL "https://crates.io/api/v1/crates/${crate}/${ver}/download" -o "$tmp/model.crate"
tar -xzf "$tmp/model.crate" -C "$tmp"
model="$tmp/${crate}-${ver}/model.mcut"

if command -v shasum >/dev/null 2>&1; then
  actual="$(shasum -a 256 "$model" | awk '{print $1}')"
else
  actual="$(sha256sum "$model" | awk '{print $1}')"
fi
if [[ "$actual" != "$sha" ]]; then
  echo "mcut model checksum mismatch: expected $sha, got $actual" >&2
  exit 1
fi

install -m 0644 "$model" "$target_dir/$out_name"
cat > "$target_dir/NOTICE-mcut.txt" <<'NOTICE'
mcut pre-trained Chinese segmentation model (mcut_zh / mcut_zh_sm 0.1.0)
Source: https://crates.io/crates/mcut_zh and https://crates.io/crates/mcut_zh_sm
Upstream repository: https://atomgit.com/i18n-site/rs
License: MulanPSL-2.0
NOTICE
echo "installed $target_dir/$out_name (Writ auto-discovers it; override with WRIT_MCUT_MODEL)"
