#include "clarc_prompt_context.h"
#include "clarc_project_tools.h"
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

#define CLARC_CONTEXT_FILE_LIMIT (80 * 1024)
#define CLARC_CONTEXT_TOTAL_LIMIT (220 * 1024)

static gboolean is_token_break(char c) {
    return c == '\0' || g_ascii_isspace(c) || c == ')' || c == ']' || c == '}' || c == ',' || c == ';';
}

static char *resolve_path(const char *cwd, const char *token) {
    if (!token || !*token) return NULL;
    char *expanded = NULL;
    if (token[0] == '~' && (token[1] == '/' || token[1] == '\0')) {
        expanded = g_build_filename(g_get_home_dir(), token + (token[1] == '/' ? 2 : 1), NULL);
    } else if (g_path_is_absolute(token)) {
        expanded = g_strdup(token);
    } else {
        expanded = g_build_filename(cwd ? cwd : ".", token, NULL);
    }
    char *canonical = realpath(expanded, NULL);
    g_free(expanded);
    return canonical ? canonical : NULL;
}

static gboolean looks_binary(const char *data, gsize len) {
    gsize check = MIN(len, 4096);
    for (gsize i = 0; i < check; i++) if (data[i] == '\0') return TRUE;
    return FALSE;
}

static void append_limited(GString *out, const char *text, gsize *total) {
    if (!text || !*text || *total >= CLARC_CONTEXT_TOTAL_LIMIT) return;
    gsize len = strlen(text);
    gsize allowed = MIN(len, CLARC_CONTEXT_TOTAL_LIMIT - *total);
    g_string_append_len(out, text, allowed);
    *total += allowed;
    if (allowed < len) g_string_append(out, "\n…[context truncated]\n");
}

static char *display_path(const char *cwd, const char *path) {
    if (cwd && path && g_str_has_prefix(path, cwd)) {
        const char *rel = path + strlen(cwd);
        if (*rel == G_DIR_SEPARATOR) return g_strdup(rel + 1);
    }
    return g_strdup(path ? path : "");
}

static void append_file_context(GString *ctx, const char *cwd, const char *label, const char *path, gsize *total) {
    if (*total >= CLARC_CONTEXT_TOTAL_LIMIT) return;
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GError *error = NULL;
        char *tree = clarc_file_tree_text(path, FALSE, 2, &error);
        char *shown = display_path(cwd, path);
        g_string_append_printf(ctx, "\n### @%s/ directory tree\n```text\n", label && *label ? label : shown);
        if (tree) append_limited(ctx, tree, total);
        else {
            char *msg = g_strdup_printf("%s\n", error ? error->message : "directory unavailable");
            append_limited(ctx, msg, total);
            g_free(msg);
        }
        g_string_append(ctx, "\n```\n");
        g_clear_error(&error);
        g_free(tree);
        g_free(shown);
        return;
    }

    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) return;
    gchar *contents = NULL;
    gsize len = 0;
    GError *error = NULL;
    if (!g_file_get_contents(path, &contents, &len, &error)) {
        g_clear_error(&error);
        return;
    }
    char *shown = display_path(cwd, path);
    g_string_append_printf(ctx, "\n### @%s\n```text\n", label && *label ? label : shown);
    if (looks_binary(contents, len)) {
        append_limited(ctx, "[binary file omitted]", total);
    } else {
        gsize clipped = MIN(len, (gsize)CLARC_CONTEXT_FILE_LIMIT);
        char *slice = g_strndup(contents, clipped);
        append_limited(ctx, slice, total);
        if (clipped < len) append_limited(ctx, "\n…[file truncated]\n", total);
        g_free(slice);
    }
    g_string_append(ctx, "\n```\n");
    g_free(shown);
    g_free(contents);
}

static char *extract_at_token(const char *start, const char **end_out) {
    const char *p = start + 1;
    if (*p == '"') {
        const char *q = strchr(p + 1, '"');
        if (!q) return NULL;
        if (end_out) *end_out = q + 1;
        return g_strndup(p + 1, (gsize)(q - p - 1));
    }
    const char *q = p;
    while (!is_token_break(*q)) q++;
    if (q == p) return NULL;
    if (end_out) *end_out = q;
    return g_strndup(p, (gsize)(q - p));
}

static void append_at_context(GString *ctx, const char *prompt, const char *cwd, gsize *total) {
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (const char *p = prompt; p && *p; p++) {
        if (*p != '@') continue;
        if (p > prompt && (g_ascii_isalnum((guchar)p[-1]) || p[-1] == '_')) continue;
        const char *end = NULL;
        char *token = extract_at_token(p, &end);
        if (!token) continue;
        char *path = resolve_path(cwd, token);
        if (path && !g_hash_table_contains(seen, path) && (g_file_test(path, G_FILE_TEST_EXISTS))) {
            g_hash_table_add(seen, g_strdup(path));
            append_file_context(ctx, cwd, token, path, total);
        }
        g_free(path);
        g_free(token);
        if (end) p = end - 1;
    }
    g_hash_table_unref(seen);
}

static char *command_candidate(const char *base, const char *name, const char *suffix) {
    char *filename = g_strdup_printf("%s%s", name, suffix);
    char *path = g_build_filename(base, filename, NULL);
    g_free(filename);
    return path;
}

static char *find_slash_command_file(const char *cwd, const char *name) {
    if (!name || !*name) return NULL;
    const char *home = g_get_home_dir();
    char *bases[] = {
        cwd ? g_build_filename(cwd, ".claude", "commands", NULL) : NULL,
        cwd ? g_build_filename(cwd, ".claude", "skills", name, NULL) : NULL,
        cwd ? g_build_filename(cwd, ".codex", "skills", name, NULL) : NULL,
        cwd ? g_build_filename(cwd, ".codex", "agents", NULL) : NULL,
        home ? g_build_filename(home, ".claude", "commands", NULL) : NULL,
        home ? g_build_filename(home, ".claude", "skills", name, NULL) : NULL,
        home ? g_build_filename(home, ".codex", "skills", name, NULL) : NULL,
        home ? g_build_filename(home, ".codex", "agents", NULL) : NULL,
        NULL
    };
    for (int i = 0; bases[i]; i++) {
        gboolean is_skill_dir = i == 1 || i == 2 || i == 5 || i == 6;
        const char *suffixes[] = { ".md", ".txt", ".toml", is_skill_dir ? "/SKILL.md" : NULL, NULL };
        for (int j = 0; suffixes[j]; j++) {
            char *path = NULL;
            if (g_str_has_prefix(suffixes[j], "/")) path = g_build_filename(bases[i], suffixes[j] + 1, NULL);
            else path = command_candidate(bases[i], name, suffixes[j]);
            if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
                for (int k = 0; bases[k]; k++) g_free(bases[k]);
                return path;
            }
            g_free(path);
        }
    }
    for (int i = 0; bases[i]; i++) g_free(bases[i]);
    return NULL;
}

static char *maybe_expand_slash_command(const char *prompt, const char *cwd, gsize *total) {
    if (!prompt || prompt[0] != '/' || prompt[1] == '/' || g_ascii_isspace(prompt[1])) return NULL;
    const char *name_start = prompt + 1;
    const char *name_end = name_start;
    while (*name_end && !g_ascii_isspace(*name_end)) name_end++;
    char *name = g_strndup(name_start, (gsize)(name_end - name_start));
    char *path = find_slash_command_file(cwd, name);
    if (!path) { g_free(name); return NULL; }

    gchar *contents = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &contents, &len, NULL) || looks_binary(contents, len)) {
        g_free(contents); g_free(path); g_free(name); return NULL;
    }
    char *args = g_strdup(name_end);
    g_strstrip(args);
    GString *out = g_string_new(NULL);
    g_string_append_printf(out, "User invoked /%s", name);
    if (*args) g_string_append_printf(out, " with arguments: %s", args);
    g_string_append(out, "\n\nSlash command / skill / agent definition:\n```markdown\n");
    append_limited(out, contents, total);
    g_string_append(out, "\n```\n\nOriginal user input:\n");
    g_string_append(out, prompt);
    g_free(contents); g_free(args); g_free(path); g_free(name);
    return g_string_free(out, FALSE);
}

char *clarc_prompt_context_expand(const char *prompt, const char *cwd) {
    if (!prompt) return g_strdup("");
    gsize total = 0;
    char *slash_expanded = maybe_expand_slash_command(prompt, cwd, &total);
    const char *base_prompt = slash_expanded ? slash_expanded : prompt;
    GString *ctx = g_string_new(NULL);
    append_at_context(ctx, prompt, cwd, &total);

    if (ctx->len == 0 && !slash_expanded) {
        g_string_free(ctx, TRUE);
        return g_strdup(prompt);
    }

    GString *out = g_string_new(base_prompt);
    if (ctx->len > 0) {
        g_string_append(out, "\n\n---\nAttached context resolved from @ mentions:");
        g_string_append(out, ctx->str);
        g_string_append(out, "\n---\nUse the attached context when answering.\n");
    }
    g_string_free(ctx, TRUE);
    g_free(slash_expanded);
    return g_string_free(out, FALSE);
}
