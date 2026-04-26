# Clarc Linux PoC

Proof-of-concept port of [Clarc](../README.md) to Linux without Electron.
The goal is to validate that the macOS design (terracotta theme, sidebar +
chat layout, NDJSON streaming) can be reproduced with **Swift + libadwaita**
while reusing the existing service-layer code (subprocess management,
event decoding, persistence).

This directory is intentionally isolated from the macOS Xcode project so
neither side blocks the other while the PoC stabilises.

## Why this stack

| Constraint | Choice |
|---|---|
| Native (no Electron, no webview) | GTK4 + libadwaita |
| Low memory under long chats | `GtkListView` + `GListModel` virtualisation (post-PoC) |
| Maximum reuse of existing Swift code | Swift 6 toolchain on Linux (`swift-bin`) |
| Hyprland (Wayland) friendly | libadwaita has first-class Wayland support |
| kime Korean IME compatibility | Standard GTK IM module path |
| Looks like the macOS version | libadwaita design language is the closest match to macOS Sonoma+ |

The fallback if Adwaita-Swift is blocked at any point is
`stackotter/swift-cross-ui`, which targets the same GTK4 backend with a more
SwiftUI-shaped API. Swap by toggling the `dependencies` block in
`Package.swift` — the service layer is GUI-agnostic.

## What this PoC validates

Three things must work before committing to the full port:

1. **Rendering parity.** A single chat window with terracotta accent,
   rounded message bubbles, pill-shaped input, and a status line — visually
   matching the macOS app at a glance.
2. **kime + Wayland input.** Korean composition (preedit, commit, cursor)
   stays correct in the input field on Hyprland with kime as the active IM.
3. **Streaming end-to-end.** Spawning the `claude` CLI, reading NDJSON from
   stdout, and streaming text deltas into the assistant bubble without
   stutter on a 60 Hz monitor.

If any of these fails, the README's "Known gaps" section below is the place
to record it; the corresponding decision tree (stay on Adwaita-Swift / move
to swift-cross-ui / move to Rust + Relm4) is in the parent design doc.

## Layout

```
linux-port/
├── Package.swift                       Swift 6 manifest, Adwaita-Swift dep
├── Resources/
│   └── style.css                       GTK CSS, mirrors ClaudeTheme palette
├── Sources/ClarcLinux/
│   ├── main.swift                      Adw.Application bootstrap + window
│   ├── ChatView.swift                  Layout port of ClarcChatKit/ChatView
│   ├── MessageBubble.swift             User / assistant bubble styles
│   ├── ClaudeService.swift             Linux port of Services/ClaudeService
│   ├── StreamEvent.swift               Minimal NDJSON event model
│   └── Theme.swift                     Color constants (paired with style.css)
└── scripts/
    └── install-deps.sh                 One-shot Arch / EndeavourOS installer
```

## Build & run (Arch / EndeavourOS)

```bash
# Install Swift 6 (AUR: swift-bin), GTK4, libadwaita, claude CLI
./scripts/install-deps.sh

# Build & run
swift build
swift run clarc-linux
```

If you use Hyprland, the window is a normal Wayland client — no special
window rules required. To enable the macOS-style background blur:

```hyprlang
# ~/.config/hypr/hyprland.conf
blur {
    enabled = true
    size = 6
    passes = 2
}
windowrulev2 = opacity 0.95 0.95, class:^(clarc-linux)$
```

## Service layer reuse plan

Files under `Clarc/Services/` and `Packages/Sources/ClarcCore/` that are
Foundation-only (no AppKit, no `Network.framework`) can be linked into this
target unchanged once the PoC graduates:

| File | Reusable | Notes |
|---|---|---|
| `Services/ClaudeService.swift` | Mostly | `os.Logger` -> stderr in this port |
| `Services/PersistenceService.swift` | Yes | Foundation only |
| `Services/BashSafety.swift` | Yes | Foundation only |
| `Services/MarketplaceService.swift` | Yes | Uses URLSession; works via FoundationNetworking |
| `Services/PermissionServer.swift` | Rewrite | `Network.framework` -> swift-nio |
| `Utilities/KeychainHelper.swift` | Rewrite | macOS Security.framework -> libsecret |
| `Services/UpdateService.swift` | Drop | Sparkle is macOS-only; AUR handles updates |
| `Packages/Sources/ClarcCore/Models/*` | Yes | Pure value types |
| `Packages/Sources/ClarcCore/Theme/*` | Partial | SwiftUI Color -> CSS classes (this PoC) |

## Known gaps (fill in during PoC verification)

- [ ] `GtkListView` virtualisation adapter for long chats
- [ ] Markdown rendering (current PoC shows raw text in assistant bubbles)
- [ ] Code block syntax highlighting via GtkSourceView
- [ ] Tool-use cards, permission modals
- [ ] kime preedit cursor accuracy in `Entry`
- [ ] SF Symbols replacement table (Lucide / Phosphor / Adwaita symbolic)
- [ ] AUR PKGBUILD for distribution
