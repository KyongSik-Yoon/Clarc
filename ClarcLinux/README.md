# Clarc Linux Native Port

This directory contains a Linux-native, non-Electron porting lane for Clarc. It is intentionally separate from the macOS SwiftUI app so the original project remains untouched while Linux-specific UI/runtime adapters can evolve independently.

## Current scope

Implemented in this port:

- Native GTK4 desktop shell: project sidebar, session list with hover remove actions, toolbar controls, chat timeline, input bar, and confirmed project/chat removal flows.
- Clarc visual language: terracotta accent, warm surfaces, rounded cards/bubbles, compact native layout.
- Claude Code subprocess streaming using the same core invocation shape as `Clarc/Services/ClaudeService.swift`:
  - `-p --input-format stream-json --output-format stream-json --verbose --include-partial-messages`
  - optional `--resume`, `--model`, `--effort`, `--permission-mode`
  - stdin NDJSON user message
  - stdout NDJSON parsing for assistant text, partial deltas, tool starts, results, and rate-limit events
- XDG-native persistence under `~/.local/share/Clarc/` using JSON schemas shaped after the Swift `Project`, `ChatSession`, and `ChatMessage` models, including row-level removal of saved project/session metadata without deleting source folders.
- Linux loopback permission hook server on ports `19836–19846`, using the same `PreToolUse` HTTP settings shape as the macOS app.
- Bash read-only auto-approval based on the existing macOS whitelist approach, with GTK Allow/Deny/Allow Session/Allow Project modal fallback for risky tools.
- AskUserQuestion hook handling with editable GTK answer entry and `updatedInput` response injection.
- Project tools sidebar: resizable file tree, git branch/status summary, worktree picker/switcher, refresh, GitHub token management, and terminal launch.
- Toolbar conversation copy: copies the active chat transcript to the system clipboard in `[Me]` / `[Claude]` text format.
- Markdown-ish structured GTK rendering for headings, bold, inline code, fenced code, bullet lists, task lists, block quotes, tool call summaries, and scrollable tables.
- Prompt context expansion for Claude Code-like `/` and `@` usage:
  - `@path` and `@"path with spaces"` attach text file contents or a shallow directory tree relative to the selected project.
  - `/name args` resolves local custom command, skill, or agent definitions from `.claude/commands`, `.codex/skills`, and `.codex/agents` under the project or home directory, then sends that definition with the original prompt.
  - GTK popover autocomplete suggests matching `/` commands/skills/agents and project files matching the `@` query while typing; Up/Down moves selection, click/Tab/Enter accepts the selected match, Esc closes it. The popover is height-bounded, left-aligned, and non-autohide so it remains above the input without stealing keyboard focus when the integrated bottom terminal reduces the chat pane height. For `@` file search, it appears immediately with a loading row while results are populated asynchronously.
- GitHub token storage through libsecret with a private XDG fallback for headless systems.
- Integrated bottom terminal: when the pinned `ClarcLinux/third_party/ghostty` submodule is available, the Terminal button embeds Ghostty's GPU-rendered surface directly in the lower chat pane via GTK `GLArea`; otherwise it falls back to the native PTY text panel. The embedded Ghostty surface loads a Clarc-only warm light palette from an app-generated cache config, leaves the user's normal Ghostty config and external Ghostty windows untouched, and wires GTK IM/preedit commits into Ghostty so Korean/Hangul input methods can toggle and compose text. The panel also offers an External button that prefers Ghostty and falls back through Kitty/Alacritty/WezTerm/GNOME Terminal/Konsole/Xfce Terminal/XTerm.
- Headless smoke/self tests plus GLib unit tests for permission safety, settings, markup, file tree, git parsing, secret storage, and terminal shell discovery.

Not yet complete parity:

- GitHub OAuth device flow and repository browsing/cloning are not fully ported yet; the current Linux lane stores a token securely and exposes token status as the foundation for that flow.
- The Terminal button opens an integrated bottom panel by default so shell context stays visually attached to the active chat/project. When a Ghostty embedded-library checkout is available under `ClarcLinux/third_party/ghostty` (or `GHOSTTY_ROOT=/path/to/ghostty` is set), ClarcLinux enables `CLARC_WITH_GHOSTTY` and uses Ghostty's embeddable C surface API for GPU terminal rendering. The bundled submodule is pinned to commit `81ab8ffa90185221782baf785e85387321e16f8d`, matching the known-good Linux embedded Ghostty structure from the sibling `limux` workspace; `ClarcLinux/.deps/ghostty` and the sibling `../../limux/ghostty` checkout are only compatibility fallbacks when the submodule has not been built yet. At startup ClarcLinux prepares Ghostty's required desktop-OpenGL GTK environment (`GDK_DISABLE=gles-api,vulkan`, `GDK_DEBUG=gl-disable-gles,vulkan-disable`) before GTK initializes, because a GLES/Vulkan GTK context can leave the Ghostty `GLArea` blank. Set `CLARC_DISABLE_GHOSTTY=1` at runtime, or build with `GHOSTTY_ROOT=/tmp/no-ghostty`, to force the PTY text fallback.
- The fallback terminal remains a native PTY shell panel, not a full SwiftTerm/VTE emulator; it strips ANSI/OSC control sequences for readable output. The Ghostty path is closer to full terminal fidelity but relies on Ghostty's still-internal embedding API and the pinned local submodule build. Set `CLARC_TERMINAL=/path/to/terminal`/`CLARC_TERMINAL=terminal-name` to override the external launcher used by the External button.
- Markdown/tool rendering is richer than plain text, but still not the full SwiftUI `ClarcChatKit` component set.
- Sparkle auto-update has no direct Linux equivalent; Flatpak/AppImage/distro packaging should own update delivery.

## Why GTK/C here?

The current container has GTK4/json-glib/C tooling installed and no Swift compiler. A Rust + GTK/libadwaita implementation is a strong longer-term direction, but this C/GTK lane gives an immediately buildable native baseline without Electron, WebView shelling, or extra dependency installation.

## Build

```bash
cd ClarcLinux
make build
```

`make build` produces `build/clarc-linux`. `make check` also builds the app and verifies the binary version path.

By default, the Makefile uses the project-local `ClarcLinux/third_party/ghostty` submodule pinned to commit `81ab8ffa90185221782baf785e85387321e16f8d`, matching the known-good Linux embedded Ghostty structure. If that checkout already has `zig-out/include/ghostty.h`, `vendor/glad/src/gl.c`, and `zig-out/lib/libghostty.so` or `ghostty-internal.so`, `make build` automatically enables the embedded Ghostty terminal. If the submodule is not built yet, the Makefile may temporarily discover `ClarcLinux/.deps/ghostty` or the sibling `../../limux/ghostty` checkout as compatibility fallbacks; if no checkout is ready, the app still builds with the native PTY text fallback.

To build the selected Ghostty checkout and then rebuild ClarcLinux with the embedded terminal, run:

```bash
cd ClarcLinux
make ghostty-build
```

This initializes or updates `ClarcLinux/third_party/ghostty`, checks out the pinned Ghostty commit, builds the embedded Ghostty shared library with Zig, cleans ClarcLinux, and rebuilds with `CLARC_WITH_GHOSTTY`. Recent Ghostty checkouts may install the shared object as `ghostty-internal.so`; the helper script accepts that name and creates the `libghostty.so` compatibility symlink required by the library SONAME. Use `make ghostty-status` to see which Ghostty checkout and source will be used. If you already have another Ghostty checkout, keep using it explicitly:

```bash
GHOSTTY_ROOT=/path/to/ghostty make build
GHOSTTY_ROOT=/path/to/ghostty make ghostty-build
```

Useful knobs:

- `GHOSTTY_URL` — alternate Ghostty git URL.
- `GHOSTTY_REF` — branch, tag, or commit to fetch before building; defaults to `81ab8ffa90185221782baf785e85387321e16f8d`.
- `GHOSTTY_UPDATE=1` — allow the helper to fetch the checkout's origin and, together with `GHOSTTY_URL`, update the origin URL.
- `GHOSTTY_BUILD_FLAGS` — Zig flags, defaulting to `-Dapp-runtime=none -Doptimize=ReleaseFast -Dcpu=baseline`.

## Headless self-test

```bash
./build/clarc-linux --self-test
make test
```

These write to temporary XDG data directories where needed and validate project/session persistence, permission safety, hook settings generation, markup conversion, prompt context expansion, file tree helpers, git status/worktree parsing, secret storage, terminal shell discovery, external terminal argv generation, and terminal ANSI sanitizing.

## Project tools and worktrees

When the selected project is inside a Git repository, Project Tools shows:

- branch/status summary (`M/A/D/?` counts),
- linked Git worktrees from `git worktree list --porcelain`,
- the current worktree highlighted,
- click-to-switch rows for other worktrees.

Switching a worktree updates the active project path, refreshes the file tree/status, and persists that selected path in Clarc's project metadata. It does not create/delete Git worktrees or modify repository files.

## Prompt context shortcuts

The Linux port invokes Claude through non-interactive stream JSON mode, so Claude Code's TUI autocomplete UI is not embedded directly. Instead, ClarcLinux provides its own native GTK popover autocomplete and expands the useful parts before sending the prompt:

```text
summarize @src/main.c
review @"docs/design note.md"
/review src/main.c
```

Resolution order for `/name`:

1. `<project>/.claude/commands/name.md|txt|toml`
2. `<project>/.claude/skills/name/SKILL.md`
3. `<project>/.codex/skills/name/SKILL.md`
4. `<project>/.codex/agents/name.md|txt|toml`
5. `~/.claude/commands/name.md|txt|toml`
6. `~/.claude/skills/name/SKILL.md`
7. `~/.codex/skills/name/SKILL.md`
8. `~/.codex/agents/name.md|txt|toml`

Unknown slash commands are passed through unchanged so Claude can still answer normally. Text context is capped to keep prompts responsive; binary files are omitted.

While typing, matching candidates appear automatically:

- `/` or `/rev` lists local Claude commands, Codex skills, and Codex agents.
- `@` or `@src` searches project files recursively and lists matching filenames with their paths.
- Use Up/Down to move through candidates while the input keeps focus; ordinary typing continues in the prompt.
- Click a row, press Tab, or press Enter to accept the selected candidate; press Esc to dismiss only the popover. Backspace/Delete keep normal text-editor behavior, deleting one character at a time and refreshing the active `/...` or `@...` suggestions.

## Run

```bash
cd ClarcLinux
make run
```

If Claude fails, the chat timeline now shows the detailed Claude CLI/result error instead of a generic error line. GTK theme import warnings for missing `~/.config/gtk-4.0/libadwaita*.css` come from the user GTK config, not from ClarcLinux.

Requirements:

- `gtk4`
- `json-glib-1.0`
- `libsecret-1`
- `util-linux` / `libutil` for PTY support
- `claude` CLI available in `PATH` or one of the searched locations:
  - `/usr/local/bin/claude`
  - `/opt/homebrew/bin/claude`
  - `~/.local/bin/claude`
  - `~/.npm-global/bin/claude`

## File map

- `src/main.c` — GTK application shell and UI state glue.
- `src/clarc_service.c` — Claude CLI subprocess streaming adapter.
- `src/clarc_permission.c` — Linux PreToolUse hook server, settings generator, Bash safety, session/project allowlists, AskUserQuestion, and GTK permission prompt.
- `src/clarc_persistence.c` — XDG JSON persistence compatible with Clarc model shapes where practical, plus saved project/session deletion helpers.
- `src/clarc_project_tools.c` — interactive file tree, git status, and git worktree helpers.
- `src/clarc_prompt_context.c` — `/` command and `@file`/`@directory` prompt context expansion.
- `src/clarc_secret.c` — GitHub token storage through libsecret plus XDG fallback.
- `src/clarc_terminal.c` — optional Ghostty `GLArea` terminal surface plus embedded PTY fallback/external launcher.
- `src/clarc_markup.c` — markdown-ish Pango markup conversion.
- `src/clarc_models.c` — project/session/message data model helpers.
- `src/clarc_theme.c` — Clarc-inspired native GTK CSS theme tokens.
- `tests/clarc_linux_tests.c` — GLib headless tests.
- `Makefile` — native build and test entry point.

## Next parity milestones

1. Implement full GitHub OAuth device flow plus repository browsing/cloning on top of the libsecret token store.
2. Harden the Ghostty embedding path: broader key translation, context menu/search, and packaging of the Ghostty runtime dependency.
3. Add fixture tests against existing Swift JSON samples and Claude NDJSON stream samples.
4. Add Linux packaging metadata for Flatpak/AppImage/distro builds.
