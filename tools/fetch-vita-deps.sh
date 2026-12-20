#!/usr/bin/env bash
set -euo pipefail

# Fetches pinned third-party source trees into $FFV_DEPS_DIR (outside git) so
# Vita EU and Host-Null builds share identical dependency revisions offline.

if [[ $# != 0 && ( $# != 1 || ${1:-} != --host-tests ) ]]; then
  echo "Usage: $0 [--host-tests]" >&2
  exit 2
fi
DEPS_DIR="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
mkdir -p "$DEPS_DIR"

fetch_tag() {
  local name="$1" url="$2" tag="$3"
  local dst="$DEPS_DIR/$name"
  if [ ! -d "$dst/.git" ]; then
    echo "[deps] Cloning $name ($tag)..."
    git clone --depth 1 --branch "$tag" "$url" "$dst"
  else
    echo "[deps] $name already present."
  fi
}

fetch_tag cglm   https://github.com/recp/cglm.git           v0.9.6
fetch_tag spdlog https://github.com/gabime/spdlog.git       v1.16.0
fetch_tag inipp  https://github.com/mcmtroffaes/inipp.git   1.0.13
if [[ ${1:-} == --host-tests ]]; then
  exit 0
fi

fetch_tag rmlui  https://github.com/mikke89/RmlUi.git       6.2
fetch_tag implot https://github.com/epezent/implot.git      v1.0

# cimgui at exact upstream commit c4461a7eadbd17b6a6a8124a8abbf499aba6318d (headers only)
CIMGUI_DIR="$DEPS_DIR/cimgui"
CIMGUI_REV="c4461a7eadbd17b6a6a8124a8abbf499aba6318d"
if [ ! -d "$CIMGUI_DIR/.git" ]; then
  echo "[deps] Cloning cimgui ($CIMGUI_REV) + imgui headers..."
  git clone --no-checkout https://github.com/cimgui/cimgui.git "$CIMGUI_DIR"
  git -C "$CIMGUI_DIR" checkout "$CIMGUI_REV"
  git -C "$CIMGUI_DIR" submodule update --init --depth 1 imgui
else
  echo "[deps] cimgui already present."
fi

echo "[deps] All pinned third-party sources ready in $DEPS_DIR."
