#include "clarc_theme.h"
#include <glib.h>

const char *clarc_theme_css(void) {
    static char *css = NULL;
    if (css) return css;

    const char *colors =
        "@define-color clarc_accent #D97757;"
        "@define-color clarc_bg #EDEAE2;"
        "@define-color clarc_sidebar #EDEAE2;"
        "@define-color clarc_surface #F5F3EC;"
        "@define-color clarc_surface2 #E8E5DC;"
        "@define-color clarc_surface3 #DDD9CE;"
        "@define-color clarc_border #CECABE;"
        "@define-color clarc_text #3C3929;"
        "@define-color clarc_text2 #6B6960;"
        "@define-color clarc_code #E8E5DC;";

    const char *layout =
        "window, .root, .main-pane { background: @clarc_bg; color: @clarc_text; }"
        "paned.root separator { background: @clarc_border; min-width: 1px; margin: 0; }"
        "paned.sidebar-split separator { background: @clarc_border; min-height: 1px; margin: 8px 0; }"
        "paned.content-split separator { background: @clarc_border; min-height: 1px; margin: 0; }"
        "paned.prompt-split separator { background: @clarc_border; min-height: 1px; margin: 0; }"
        ".sidebar { background: @clarc_sidebar; border-right: 0; }"
        ".sidebar-section { background: transparent; }"
        ".panel { background: @clarc_surface; border: 1px solid @clarc_border; border-radius: 12px; }"
        ".toolbar { background: @clarc_surface2; border-bottom: 1px solid @clarc_border; }"
        ".toolbar .title { min-height: 34px; }"
        ".section-title { font-size: 12px; font-weight: 700; color: @clarc_text2; letter-spacing: .08em; }";

    const char *sidebar =
        ".project-row, .session-row, .worktree-row { padding: 4px; border-radius: 8px; }"
        ".project-row:hover, .session-row:hover, .worktree-row:hover { background: @clarc_surface3; }"
        ".worktree-trigger { margin-top: 2px; }"
        ".worktree-popover contents { background: @clarc_surface; border: 1px solid @clarc_border; border-radius: 12px; padding: 8px; }"
        ".worktree-list { min-width: 320px; }"
        ".worktree-choice { background: transparent; color: @clarc_text; border-radius: 8px; padding: 8px 10px; }"
        ".worktree-choice:hover { background: @clarc_surface3; }"
        ".worktree-title { font-weight: 700; color: @clarc_text; }"
        ".worktree-path { font-size: 11px; color: @clarc_text2; }"
        ".row-main { background: transparent; color: @clarc_text; border-radius: 7px; padding: 7px 8px; }"
        ".row-delete, .row-rename { background: transparent; color: @clarc_text2; border-radius: 999px; min-width: 28px; min-height: 28px; padding: 0; font-weight: 700; }"
        ".row-rename:hover { background: @clarc_surface2; color: @clarc_text; }"
        ".row-delete:hover { background: #F4D8D2; color: #8A3328; }"
        ".selected-row, .selected-row:hover { background: alpha(@clarc_accent, .18); }"
        ".selected-row .row-main { font-weight: 700; color: @clarc_text; }";

    const char *chat =
        ".chat, .chat > viewport, .chat-area { background: @clarc_bg; }"
        ".bubble { padding: 12px 14px; border-radius: 14px; margin: 6px 12px; }"
        ".bubble-user { background: @clarc_text; color: @clarc_bg; }"
        ".bubble-assistant { background: @clarc_code; color: @clarc_text; border: 1px solid @clarc_border; }"
        ".bubble-error { background: #F4D8D2; color: #8A3328; border: 1px solid #D48B7C; }"
        ".message-copy-button { background: alpha(@clarc_surface, .88); color: @clarc_text2; border: 1px solid alpha(@clarc_border, .75); border-radius: 999px; padding: 3px 8px; font-size: 11px; font-weight: 700; }"
        ".message-copy-button:hover { background: @clarc_surface; color: @clarc_text; }"
        ".message-content { background: transparent; }"
        ".message-text { line-height: 1.35; }"
        ".markdown-table-scroll { background: alpha(@clarc_bg, .35); border: 1px solid @clarc_border; border-radius: 10px; margin: 4px 0; }"
        ".markdown-table, .markdown-table-scroll > viewport { background: transparent; }"
        ".markdown-table-cell { padding: 7px 10px; border-bottom: 1px solid alpha(@clarc_border, .75); border-right: 1px solid alpha(@clarc_border, .55); font-family: monospace; }"
        ".markdown-table-header { background: alpha(@clarc_surface3, .65); color: @clarc_text; }";

    const char *input =
        ".prompt-pane { background: @clarc_bg; }"
        ".status-strip { background: @clarc_bg; border-top: 0; padding: 5px 12px 4px 12px; }"
        ".status-strip-state { color: @clarc_text2; font-size: 12px; font-weight: 600; }"
        ".status-strip-dot { color: alpha(@clarc_text2, .55); font-size: 12px; }"
        ".status-strip-path { color: @clarc_text2; font-size: 12px; }"
        ".status-strip-state.error, .status-strip-path.error { color: #8A3328; }"
        ".inputbar { background: @clarc_bg; border-top: 0; padding: 8px 10px 10px 10px; }"
        ".clarc-entry { background: @clarc_code; border: 1px solid @clarc_border; border-radius: 20px; padding: 8px 12px; }"
        ".clarc-entry > viewport, .clarc-entry textview, textview.clarc-input, textview.clarc-input text { background: @clarc_code; color: @clarc_text; }"
        "textview.clarc-input { padding: 2px 0; }"
        ".accent-button { background: @clarc_accent; color: white; border-radius: 8px; padding: 7px 12px; font-weight: 600; }"
        ".secondary-button { background: @clarc_surface3; color: @clarc_text; border-radius: 8px; padding: 7px 12px; }"
        ".muted { color: @clarc_text2; }"
        ".status { color: @clarc_text2; font-size: 12px; }"
        ".tool { font-family: monospace; background: @clarc_surface3; border-radius: 8px; padding: 8px; }";

    const char *terminal =
        ".terminal-panel { background: @clarc_surface; border-top: 1px solid @clarc_border; }"
        ".terminal-header { background: @clarc_surface2; border-bottom: 1px solid @clarc_border; padding: 6px 8px; }"
        ".terminal-title { font-weight: 700; color: @clarc_text; }"
        ".terminal-path { color: @clarc_text2; font-size: 11px; }"
        ".terminal-scroll, .terminal-scroll > viewport, textview.terminal-view, textview.terminal-view text { background: #1F1E1A; color: #EDEAE2; }"
        "textview.terminal-view { padding: 8px; font-family: monospace; }"
        ".terminal-entry { background: @clarc_code; color: @clarc_text; border: 1px solid @clarc_border; border-radius: 10px; padding: 8px 10px; margin: 8px; }";

    const char *completion =
        ".completion-popover contents { background: @clarc_surface; border: 1px solid @clarc_border; border-radius: 12px; padding: 6px; }"
        ".completion-list { min-width: 280px; }"
        ".completion-row { background: transparent; border-radius: 8px; padding: 7px 9px; }"
        ".completion-row:hover, .completion-row-selected { background: @clarc_surface3; }"
        ".completion-row-selected { box-shadow: inset 3px 0 @clarc_accent; }"
        ".completion-title { font-weight: 700; color: @clarc_text; }"
        ".completion-detail { font-size: 11px; color: @clarc_text2; }";

    const char *diff =
        ".diff-scroll { background: @clarc_surface3; border-radius: 8px; padding: 6px; }"
        ".diff-panel, .diff-scroll > viewport { background: transparent; }"
        ".diff-title { font-weight: 700; color: @clarc_text; padding: 2px 4px 4px 4px; }"
        ".diff-stats { margin: 0 0 2px 0; }"
        ".diff-stat-card { background: alpha(@clarc_surface, .55); border: 1px solid alpha(@clarc_border, .65); border-radius: 8px; padding: 5px 4px; }"
        ".diff-stat-value { font-weight: 800; color: @clarc_text; font-size: 13px; }"
        ".diff-stat-caption { color: @clarc_text2; font-size: 10px; }"
        ".diff-file-expander { border-radius: 7px; }"
        ".diff-file-row { border-radius: 7px; padding: 3px 4px; }"
        ".diff-file-row:hover { background: alpha(@clarc_surface, .55); }"
        ".diff-status-badge { border-radius: 6px; min-width: 24px; padding: 1px 4px; font-family: monospace; font-weight: 800; font-size: 11px; }"
        ".diff-status-added { background: #DDE8D2; color: #3E6B35; }"
        ".diff-status-modified { background: #E7E0C9; color: #7B5D1E; }"
        ".diff-status-deleted { background: #F1D8D2; color: #8A3328; }"
        ".diff-status-renamed { background: #D8E0EA; color: #395E78; }"
        ".diff-status-other { background: @clarc_surface2; color: @clarc_text2; }"
        ".diff-file-path { color: @clarc_text; font-family: monospace; font-size: 12px; }"
        ".diff-file-language, .diff-language { color: @clarc_text2; background: alpha(@clarc_surface, .65); border-radius: 7px; padding: 1px 6px; font-size: 10px; font-weight: 700; }"
        ".diff-open-button { background: alpha(@clarc_surface, .65); color: @clarc_text2; border-radius: 7px; min-width: 26px; min-height: 24px; padding: 0 6px; font-weight: 800; }"
        ".diff-open-button:hover { background: @clarc_surface; color: @clarc_text; }"
        ".diff-detail { background: alpha(@clarc_surface, .45); border: 1px solid alpha(@clarc_border, .65); border-radius: 9px; margin: 2px 0 6px 18px; padding: 6px; }"
        ".diff-detail-header { margin-bottom: 4px; }"
        ".diff-legend { color: @clarc_text2; font-size: 10px; }"
        ".diff-line { font-family: monospace; font-size: 11px; padding: 1px 5px; border-radius: 4px; }"
        ".diff-line-meta { color: @clarc_text2; background: alpha(@clarc_surface2, .45); }"
        ".diff-line-hunk { color: #395E78; background: #D8E0EA; font-weight: 700; }"
        ".diff-line-added { color: #295A2B; background: alpha(#DDE8D2, .85); }"
        ".diff-line-deleted { color: #8A3328; background: alpha(#F1D8D2, .85); }"
        ".diff-line-context { color: @clarc_text; background: transparent; }"
        ".diff-viewer { background: @clarc_bg; color: @clarc_text; }"
        ".diff-viewer-header { background: @clarc_surface2; border-bottom: 1px solid @clarc_border; padding: 8px 10px; }"
        ".diff-viewer-title { font-weight: 800; color: @clarc_text; }"
        ".diff-viewer-engine { color: @clarc_text2; font-size: 11px; }"
        ".diff-viewer-scroll, .diff-viewer-scroll > viewport, textview.diff-viewer-text, textview.diff-viewer-text text { background: @clarc_surface; color: @clarc_text; }"
        "textview.diff-viewer-text { padding: 10px; font-family: monospace; }"
        ".diff-viewer-plain { background: @clarc_surface; padding: 8px 0; }"
        ".diff-viewer-line-row { border-bottom: 1px solid alpha(@clarc_border, .28); }"
        ".diff-viewer-line-number { color: alpha(@clarc_text2, .72); background: alpha(@clarc_surface2, .72); border-right: 1px solid alpha(@clarc_border, .7); min-width: 48px; padding: 2px 8px; font-family: monospace; font-size: 12px; }"
        ".diff-viewer-line-content { color: @clarc_text; padding: 2px 10px; font-family: monospace; font-size: 12px; }"
        ".diff-viewer-line-row.diff-line-meta { background: alpha(@clarc_surface2, .65); }"
        ".diff-viewer-line-row.diff-line-hunk { background: #D8E0EA; }"
        ".diff-viewer-line-row.diff-line-added { background: #DDE8D2; }"
        ".diff-viewer-line-row.diff-line-deleted { background: #F1D8D2; }"
        ".diff-viewer-line-row.diff-line-hunk .diff-viewer-line-content { color: #395E78; font-weight: 800; }"
        ".diff-viewer-line-row.diff-line-added .diff-viewer-line-content { color: #295A2B; }"
        ".diff-viewer-line-row.diff-line-deleted .diff-viewer-line-content { color: #8A3328; }"
        ".diff-viewer-line-row.diff-line-meta .diff-viewer-line-content { color: @clarc_text2; }";

    css = g_strconcat(colors, layout, sidebar, chat, input, terminal, completion, diff, NULL);
    return css;
}
