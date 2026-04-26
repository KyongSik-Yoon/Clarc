#!/usr/bin/env bash
# One-shot dependency installer for the Linux PoC on Arch / EndeavourOS.
#
# Installs:
#   - swift          (AUR: swift-bin) — Swift 6 toolchain for Linux
#   - gtk4           (libadwaita backend)
#   - libadwaita     (modern GNOME widgets)
#   - gtksourceview5 (used by the message-rendering pass after PoC)
#   - vte4           (terminal widget; used by the post-PoC terminal tab)
#   - claude-code    (the CLI this app drives)
#
# Run with: ./scripts/install-deps.sh
set -euo pipefail

if ! command -v paru >/dev/null && ! command -v yay >/dev/null; then
    echo "An AUR helper (paru or yay) is required to install swift-bin." >&2
    exit 1
fi

AUR=paru
if ! command -v paru >/dev/null; then AUR=yay; fi

sudo pacman -S --needed --noconfirm \
    base-devel \
    gtk4 \
    libadwaita \
    gtksourceview5 \
    vte4 \
    pkgconf \
    git

"$AUR" -S --needed --noconfirm swift-bin

if ! command -v claude >/dev/null; then
    echo
    echo "claude CLI not found on PATH. Install it via your usual route, e.g.:"
    echo "    npm install -g @anthropic-ai/claude-code"
    echo "    # or: bun install -g @anthropic-ai/claude-code"
fi

cat <<'EOF'

Done. Verify the toolchain:

    swift --version
    pkg-config --modversion gtk4 libadwaita-1
    claude --version

Then build the PoC:

    cd linux-port
    swift build
    swift run clarc-linux
EOF
