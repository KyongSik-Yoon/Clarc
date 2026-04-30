#include "clarc_markup.h"
#include <glib.h>
#include <string.h>

static char *strip_copy(const char *s) {
    char *copy = g_strdup(s ? s : "");
    return g_strstrip(copy);
}

static guint display_width(const char *s) {
    guint width = 0;
    for (const char *p = s; p && *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        width += g_unichar_iswide(c) ? 2 : 1;
    }
    return width;
}

static void append_padding(GString *out, guint count) {
    for (guint i = 0; i < count; i++) g_string_append_c(out, ' ');
}

static void append_inline(GString *out, const char *line) {
    gboolean code = FALSE, bold = FALSE;
    for (const char *p = line; *p;) {
        if (g_str_has_prefix(p, "**")) {
            g_string_append(out, bold ? "</b>" : "<b>"); bold = !bold; p += 2;
        } else if (*p == '`') {
            g_string_append(out, code ? "</tt>" : "<tt>"); code = !code; p++;
        } else {
            const char *next = g_utf8_next_char(p);
            char *escaped = g_markup_escape_text(p, next - p);
            g_string_append(out, escaped);
            g_free(escaped);
            p = next;
        }
    }
    if (code) g_string_append(out, "</tt>");
    if (bold) g_string_append(out, "</b>");
}

static gboolean line_has_pipe_cells(const char *line) {
    if (!line) return FALSE;
    const char *pipe = strchr(line, '|');
    return pipe && strchr(pipe + 1, '|');
}

static gboolean is_table_separator_line(const char *line) {
    if (!line_has_pipe_cells(line)) return FALSE;
    gboolean saw_dash = FALSE;
    for (const char *p = line; *p; p++) {
        if (*p == '-') saw_dash = TRUE;
        else if (*p == '|' || *p == ':' || g_ascii_isspace(*p)) continue;
        else return FALSE;
    }
    return saw_dash;
}

static GPtrArray *split_table_cells(const char *line) {
    GPtrArray *cells = g_ptr_array_new_with_free_func(g_free);
    char **parts = g_strsplit(line ? line : "", "|", -1);
    int start = 0;
    int end = g_strv_length(parts);
    if (end > 0 && *g_strstrip(parts[0]) == '\0') start = 1;
    if (end > start && *g_strstrip(parts[end - 1]) == '\0') end--;
    for (int i = start; i < end; i++) g_ptr_array_add(cells, strip_copy(parts[i]));
    g_strfreev(parts);
    return cells;
}

static gboolean begins_markdown_table(char **lines, int i) {
    return lines[i] && lines[i + 1] && line_has_pipe_cells(lines[i]) && is_table_separator_line(lines[i + 1]);
}

static int append_table(GString *out, char **lines, int start) {
    GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
    GPtrArray *header = split_table_cells(lines[start]);
    guint cols = header->len;
    g_ptr_array_add(rows, header);

    int i = start + 2;
    for (; lines[i] && line_has_pipe_cells(lines[i]); i++) {
        GPtrArray *row = split_table_cells(lines[i]);
        if (row->len > cols) cols = row->len;
        g_ptr_array_add(rows, row);
    }

    guint *widths = g_new0(guint, cols ? cols : 1);
    for (guint r = 0; r < rows->len; r++) {
        GPtrArray *row = g_ptr_array_index(rows, r);
        for (guint c = 0; c < row->len; c++) {
            const char *cell = g_ptr_array_index(row, c);
            widths[c] = MAX(widths[c], display_width(cell));
        }
    }

    g_string_append(out, "<tt>");
    for (guint r = 0; r < rows->len; r++) {
        GPtrArray *row = g_ptr_array_index(rows, r);
        for (guint c = 0; c < cols; c++) {
            const char *cell = c < row->len ? g_ptr_array_index(row, c) : "";
            char *escaped = g_markup_escape_text(cell, -1);
            if (r == 0) g_string_append(out, "<b>");
            g_string_append(out, escaped);
            if (r == 0) g_string_append(out, "</b>");
            guint pad = widths[c] > display_width(cell) ? widths[c] - display_width(cell) : 0;
            append_padding(out, pad + (c + 1 < cols ? 3 : 0));
            g_free(escaped);
        }
        g_string_append_c(out, '\n');
        if (r == 0) {
            for (guint c = 0; c < cols; c++) {
                guint len = widths[c] ? widths[c] : 3;
                for (guint k = 0; k < len; k++) g_string_append(out, "─");
                if (c + 1 < cols) g_string_append(out, "───");
            }
            g_string_append_c(out, '\n');
        }
    }
    if (out->len > 0 && out->str[out->len - 1] == '\n') g_string_truncate(out, out->len - 1);
    g_string_append(out, "</tt>");

    g_free(widths);
    g_ptr_array_unref(rows);
    return i;
}

static gboolean append_task_item(GString *out, const char *line) {
    if (g_str_has_prefix(line, "- [x] ") || g_str_has_prefix(line, "- [X] ")) {
        g_string_append(out, "<span foreground='#4F7F3A'>✓</span> ");
        append_inline(out, line + 6);
        return TRUE;
    }
    if (g_str_has_prefix(line, "- [ ] ")) {
        g_string_append(out, "<span foreground='#8D897E'>□</span> ");
        append_inline(out, line + 6);
        return TRUE;
    }
    return FALSE;
}

static gboolean append_ordered_item(GString *out, const char *line) {
    const char *dot = strchr(line, '.');
    if (!dot || dot == line || !g_ascii_isspace(dot[1])) return FALSE;
    for (const char *p = line; p < dot; p++) if (!g_ascii_isdigit(*p)) return FALSE;
    g_string_append(out, "<span foreground='#6B6960'>");
    char *num = g_markup_escape_text(line, dot - line + 1);
    g_string_append(out, num);
    g_string_append(out, "</span> ");
    append_inline(out, dot + 2);
    g_free(num);
    return TRUE;
}

static gboolean append_tool_line(GString *out, const char *line) {
    if (!g_str_has_prefix(line, "Tool: ")) return FALSE;
    g_string_append(out, "<span foreground='#6B6960' size='small'>↳ ");
    char *escaped = g_markup_escape_text(line, -1);
    g_string_append(out, escaped);
    g_string_append(out, "</span>");
    g_free(escaped);
    return TRUE;
}

char *clarc_markdown_to_pango(const char *text) {
    if (!text) return g_strdup("");
    GString *out = g_string_new(NULL);
    char **lines = g_strsplit(text, "\n", -1);
    gboolean in_code = FALSE;
    for (int i = 0; lines[i]; i++) {
        const char *line = lines[i];
        if (!in_code && begins_markdown_table(lines, i)) {
            i = append_table(out, lines, i) - 1;
            if (lines[i + 1]) g_string_append_c(out, '\n');
            continue;
        }
        if (g_str_has_prefix(line, "```")) {
            if (!in_code) g_string_append(out, "<tt>"); else g_string_append(out, "</tt>");
            in_code = !in_code;
            if (lines[i + 1]) g_string_append_c(out, '\n');
            continue;
        }
        if (in_code) {
            char *escaped = g_markup_escape_text(line, -1);
            g_string_append(out, escaped);
            g_free(escaped);
        } else if (g_str_has_prefix(line, "### ")) {
            g_string_append(out, "<span weight='bold' size='large'>"); append_inline(out, line + 4); g_string_append(out, "</span>");
        } else if (g_str_has_prefix(line, "## ")) {
            g_string_append(out, "<span size='x-large' weight='bold'>"); append_inline(out, line + 3); g_string_append(out, "</span>");
        } else if (g_str_has_prefix(line, "# ")) {
            g_string_append(out, "<span size='xx-large' weight='bold'>"); append_inline(out, line + 2); g_string_append(out, "</span>");
        } else if (append_task_item(out, line)) {
        } else if (g_str_has_prefix(line, "- ") || g_str_has_prefix(line, "* ")) {
            g_string_append(out, "<span foreground='#6B6960'>•</span> "); append_inline(out, line + 2);
        } else if (append_ordered_item(out, line)) {
        } else if (g_str_has_prefix(line, "> ")) {
            g_string_append(out, "<span foreground='#6B6960'>▌ </span><i>"); append_inline(out, line + 2); g_string_append(out, "</i>");
        } else if (append_tool_line(out, line)) {
        } else {
            append_inline(out, line);
        }
        if (lines[i + 1]) g_string_append_c(out, '\n');
    }
    if (in_code) g_string_append(out, "</tt>");
    g_strfreev(lines);
    return g_string_free(out, FALSE);
}
