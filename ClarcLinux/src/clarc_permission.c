#include "clarc_permission.h"
#include <json-glib/json-glib.h>
#include <gio/gio.h>
#include <string.h>
#include <errno.h>

#define CLARC_PERMISSION_TIMEOUT_SECONDS 300

struct _ClarcPermissionServer {
    GtkWindow *parent;
    GSocketService *service;
    guint16 port;
    char *secret;
    char *run_token;
    char *project_key;
    char *base_dir;
    char *allowlist_path;
    GHashTable *session_tool_allows; /* key: sessionId\ntool */
    GHashTable *bash_allowlists;     /* key: project path, value: GHashTable command set */
    GMutex mutex;
};

typedef enum {
    PROMPT_DENY = 0,
    PROMPT_ALLOW_ONCE = 1,
    PROMPT_ALLOW_SESSION = 2,
    PROMPT_ALLOW_PROJECT = 3
} PromptDecision;

typedef struct {
    ClarcPermissionServer *server;
    char *tool_name;
    char *tool_use_id;
    char *session_id;
    char *command;
    char *summary;
    char *question;
    GPtrArray *options; /* char* */
    char *answer;
    PromptDecision decision;
    gboolean completed;
    gboolean is_bash;
    gboolean is_ask;
    GMutex mutex;
    GCond cond;
} PermissionPrompt;

static char *new_token(void) {
#if GLIB_CHECK_VERSION(2,52,0)
    return g_uuid_string_random();
#else
    return g_strdup_printf("%08x%08x", g_random_int(), g_random_int());
#endif
}

static char *permission_base_dir(void) {
    return g_build_filename(g_get_user_data_dir(), "Clarc", NULL);
}

static GHashTable *new_string_set(void) {
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

ClarcPermissionServer *clarc_permission_server_new(GtkWindow *parent) {
    ClarcPermissionServer *server = g_new0(ClarcPermissionServer, 1);
    server->parent = parent;
    server->secret = new_token();
    server->run_token = new_token();
    server->base_dir = permission_base_dir();
    server->allowlist_path = g_build_filename(server->base_dir, "bash_allowlist.json", NULL);
    server->session_tool_allows = new_string_set();
    server->bash_allowlists = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_hash_table_unref);
    g_mutex_init(&server->mutex);
    return server;
}

static void load_bash_allowlist(ClarcPermissionServer *server) {
    g_mutex_lock(&server->mutex);
    if (!g_file_test(server->allowlist_path, G_FILE_TEST_EXISTS)) { g_mutex_unlock(&server->mutex); return; }
    JsonParser *parser = json_parser_new();
    if (json_parser_load_from_file(parser, server->allowlist_path, NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        if (JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *obj = json_node_get_object(root);
            GList *projects = json_object_get_members(obj);
            for (GList *l = projects; l; l = l->next) {
                const char *project = l->data;
                JsonArray *arr = json_object_get_array_member(obj, project);
                GHashTable *set = new_string_set();
                for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                    g_hash_table_add(set, g_strdup(json_array_get_string_element(arr, i)));
                }
                g_hash_table_replace(server->bash_allowlists, g_strdup(project), set);
            }
            g_list_free(projects);
        }
    }
    g_object_unref(parser);
    g_mutex_unlock(&server->mutex);
}

static void persist_bash_allowlist_locked(ClarcPermissionServer *server) {
    g_mkdir_with_parents(server->base_dir, 0700);
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, server->bash_allowlists);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        json_builder_set_member_name(b, key);
        json_builder_begin_array(b);
        GHashTableIter cmd_iter;
        gpointer cmd;
        g_hash_table_iter_init(&cmd_iter, value);
        while (g_hash_table_iter_next(&cmd_iter, &cmd, NULL)) json_builder_add_string_value(b, cmd);
        json_builder_end_array(b);
    }
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    json_generator_set_pretty(gen, TRUE);
    json_generator_to_file(gen, server->allowlist_path, NULL);
    json_node_free(root);
    g_object_unref(gen);
    g_object_unref(b);
}

void clarc_permission_server_free(ClarcPermissionServer *server) {
    if (!server) return;
    if (server->service) {
        g_socket_service_stop(server->service);
        g_object_unref(server->service);
    }
    g_free(server->secret);
    g_free(server->run_token);
    g_free(server->project_key);
    g_free(server->base_dir);
    g_free(server->allowlist_path);
    g_hash_table_unref(server->session_tool_allows);
    g_hash_table_unref(server->bash_allowlists);
    g_mutex_clear(&server->mutex);
    g_free(server);
}

void clarc_permission_server_refresh_run_token(ClarcPermissionServer *server) {
    g_mutex_lock(&server->mutex);
    g_free(server->run_token);
    server->run_token = new_token();
    g_mutex_unlock(&server->mutex);
}

void clarc_permission_server_set_project_key(ClarcPermissionServer *server, const char *project_key) {
    g_mutex_lock(&server->mutex);
    g_free(server->project_key);
    server->project_key = g_strdup(project_key ? project_key : "");
    g_mutex_unlock(&server->mutex);
}

guint16 clarc_permission_server_port(ClarcPermissionServer *server) { return server ? server->port : 0; }

static gboolean has_write_redirect(const char *segment) {
    if (!segment || !strchr(segment, '>')) return FALSE;
    char *copy = g_strdup(segment);
    const char *allowed[] = { ">/dev/null", "2>/dev/null", "2>&1", NULL };
    for (int i = 0; allowed[i]; i++) {
        char **parts = g_strsplit(copy, allowed[i], -1);
        char *joined = g_strjoinv("", parts);
        g_strfreev(parts); g_free(copy); copy = joined;
    }
    gboolean blocked = strchr(copy, '>') != NULL;
    g_free(copy);
    return blocked;
}

static gboolean strv_contains(const char * const *items, const char *needle) {
    for (int i = 0; items[i]; i++) if (g_strcmp0(items[i], needle) == 0) return TRUE;
    return FALSE;
}

static gboolean segment_is_safe(const char *segment) {
    static const char *safe[] = { "cat", "head", "tail", "less", "more", "wc", "file", "stat", "ls", "pwd", "echo", "printf", "date", "whoami", "hostname", "uname", "which", "where", "type", "command", "find", "grep", "rg", "ag", "ack", "fd", "locate", "git", "env", "printenv", "set", "npm", "yarn", "pnpm", "bun", "cargo", "pip", "pip3", "go", "rustup", "node", "python", "python3", "ruby", "java", "javac", "claude", "df", "du", "free", "top", "htop", "ps", "uptime", "lsof", "tree", "realpath", "dirname", "basename", "diff", "cmp", "comm", "sort", "uniq", "cut", "awk", "sed", "jq", "yq", "xargs", "tr", NULL };
    static const char *git_mutating[] = { "push", "commit", "merge", "rebase", "reset", "checkout", "switch", "branch", "tag", "stash", "cherry-pick", "revert", "am", "apply", "clean", "rm", "mv", "restore", "bisect", "pull", "fetch", "clone", "init", "submodule", "worktree", "gc", "prune", "filter-branch", NULL };
    static const char *pkg_mutating[] = { "install", "i", "add", "remove", "uninstall", "publish", "run", "exec", "dlx", "npx", "create", "init", "link", "unlink", "pack", "deprecate", NULL };
    if (has_write_redirect(segment)) return FALSE;
    char **parts = g_strsplit_set(segment, " \t\n", -1);
    GPtrArray *tokens = g_ptr_array_new();
    for (int i = 0; parts[i]; i++) if (*parts[i]) g_ptr_array_add(tokens, parts[i]);
    if (tokens->len == 0) { g_ptr_array_free(tokens, TRUE); g_strfreev(parts); return FALSE; }
    guint cmd_idx = strchr(g_ptr_array_index(tokens, 0), '=') ? 1 : 0;
    if (cmd_idx >= tokens->len) { g_ptr_array_free(tokens, TRUE); g_strfreev(parts); return FALSE; }
    const char *cmd = g_ptr_array_index(tokens, cmd_idx);
    const char *base = strrchr(cmd, '/'); base = base ? base + 1 : cmd;
    gboolean ok = strv_contains(safe, base);
    const char *sub = (cmd_idx + 1 < tokens->len) ? g_ptr_array_index(tokens, cmd_idx + 1) : NULL;
    if (ok && g_strcmp0(base, "git") == 0 && sub && strv_contains(git_mutating, sub)) ok = FALSE;
    if (ok && (g_strcmp0(base, "npm") == 0 || g_strcmp0(base, "yarn") == 0 || g_strcmp0(base, "pnpm") == 0 || g_strcmp0(base, "bun") == 0) && sub && strv_contains(pkg_mutating, sub)) ok = FALSE;
    if (ok && g_strcmp0(base, "claude") == 0 && sub && (g_strcmp0(sub, "config") == 0 || g_strcmp0(sub, "login") == 0 || g_strcmp0(sub, "logout") == 0)) ok = FALSE;
    g_ptr_array_free(tokens, TRUE); g_strfreev(parts);
    return ok;
}

gboolean clarc_permission_bash_is_safe_read_only(const char *command) {
    if (!command) return FALSE;
    char *trimmed = g_strdup(command); g_strstrip(trimmed);
    if (!*trimmed) { g_free(trimmed); return FALSE; }
    GRegex *separator = g_regex_new("\\s*(?:;|&&|\\|\\||\\|)\\s*", 0, 0, NULL);
    char **segments = g_regex_split(separator, trimmed, 0);
    gboolean ok = TRUE;
    for (int i = 0; segments[i]; i++) if (*segments[i] && !segment_is_safe(segments[i])) { ok = FALSE; break; }
    g_strfreev(segments); g_regex_unref(separator); g_free(trimmed);
    return ok;
}

char *clarc_permission_server_generate_settings(ClarcPermissionServer *server) {
    g_mutex_lock(&server->mutex);
    char *url = g_strdup_printf("http://127.0.0.1:%u/hook/pre-tool-use/%s/%s", server->port, server->secret, server->run_token);
    g_mutex_unlock(&server->mutex);
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b); json_builder_set_member_name(b, "hooks"); json_builder_begin_object(b);
    json_builder_set_member_name(b, "PreToolUse"); json_builder_begin_array(b); json_builder_begin_object(b);
    json_builder_set_member_name(b, "matcher"); json_builder_add_string_value(b, "^(Bash|Edit|Write|MultiEdit|AskUserQuestion|mcp__.*)$");
    json_builder_set_member_name(b, "hooks"); json_builder_begin_array(b); json_builder_begin_object(b);
    json_builder_set_member_name(b, "type"); json_builder_add_string_value(b, "http");
    json_builder_set_member_name(b, "url"); json_builder_add_string_value(b, url);
    json_builder_set_member_name(b, "timeout"); json_builder_add_int_value(b, CLARC_PERMISSION_TIMEOUT_SECONDS);
    json_builder_end_object(b); json_builder_end_array(b); json_builder_end_object(b); json_builder_end_array(b); json_builder_end_object(b); json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new(); JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root); json_generator_set_pretty(gen, TRUE);
    char *json = json_generator_to_data(gen, NULL);
    json_node_free(root); g_object_unref(gen); g_object_unref(b); g_free(url);
    return json;
}

char *clarc_permission_server_write_settings_file(ClarcPermissionServer *server, GError **error) {
    char *json = clarc_permission_server_generate_settings(server);
    char *name = g_strdup_printf("clarc-linux-hooks-%s.json", server->run_token);
    char *path = g_build_filename(g_get_tmp_dir(), name, NULL);
    if (!g_file_set_contents(path, json, -1, error)) { g_free(json); g_free(name); g_free(path); return NULL; }
    g_free(json); g_free(name); return path;
}

static void prompt_free(PermissionPrompt *prompt) {
    if (!prompt) return;
    g_free(prompt->tool_name); g_free(prompt->tool_use_id); g_free(prompt->session_id); g_free(prompt->command); g_free(prompt->summary); g_free(prompt->question); g_free(prompt->answer);
    if (prompt->options) g_ptr_array_unref(prompt->options);
    g_mutex_clear(&prompt->mutex); g_cond_clear(&prompt->cond); g_free(prompt);
}

static char *summarize_tool(JsonObject *root, const char *tool_name) {
    if (g_strcmp0(tool_name, "Bash") == 0 && json_object_has_member(root, "tool_input")) {
        JsonObject *input = json_object_get_object_member(root, "tool_input");
        if (json_object_has_member(input, "command")) return g_strdup(json_object_get_string_member(input, "command"));
    }
    JsonGenerator *gen = json_generator_new(); JsonNode *node = json_node_init_object(json_node_alloc(), root);
    json_generator_set_root(gen, node); char *raw = json_generator_to_data(gen, NULL);
    json_node_free(node); g_object_unref(gen); if (strlen(raw) > 1200) raw[1200] = '\0'; return raw;
}

static void extract_ask(JsonObject *root, PermissionPrompt *prompt) {
    prompt->options = g_ptr_array_new_with_free_func(g_free);
    if (!json_object_has_member(root, "tool_input")) return;
    JsonObject *input = json_object_get_object_member(root, "tool_input");
    if (!json_object_has_member(input, "questions")) return;
    JsonArray *questions = json_object_get_array_member(input, "questions");
    if (!questions || json_array_get_length(questions) == 0) return;
    JsonObject *q = json_array_get_object_element(questions, 0);
    prompt->question = g_strdup(json_object_get_string_member_with_default(q, "question", "Question"));
    if (json_object_has_member(q, "options")) {
        JsonArray *opts = json_object_get_array_member(q, "options");
        for (guint i = 0; opts && i < json_array_get_length(opts); i++) {
            JsonObject *opt = json_array_get_object_element(opts, i);
            const char *label = json_object_get_string_member_with_default(opt, "label", NULL);
            if (label) g_ptr_array_add(prompt->options, g_strdup(label));
        }
    }
}

static void permission_dialog_response(GtkDialog *dialog, int response, gpointer user_data) {
    PermissionPrompt *prompt = user_data;
    GtkWidget *entry = g_object_get_data(G_OBJECT(dialog), "answer-entry");
    g_mutex_lock(&prompt->mutex);
    if (entry) prompt->answer = g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry)));
    prompt->decision = response == GTK_RESPONSE_ACCEPT ? PROMPT_ALLOW_ONCE : response == 2 ? PROMPT_ALLOW_SESSION : response == 3 ? PROMPT_ALLOW_PROJECT : PROMPT_DENY;
    prompt->completed = TRUE;
    g_cond_signal(&prompt->cond);
    g_mutex_unlock(&prompt->mutex);
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static gboolean show_permission_dialog(gpointer user_data) {
    PermissionPrompt *prompt = user_data;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Claude Code Permission", prompt->server->parent, GTK_DIALOG_MODAL, "Deny", GTK_RESPONSE_REJECT, "Allow", GTK_RESPONSE_ACCEPT, NULL);
    if (prompt->session_id && *prompt->session_id) gtk_dialog_add_button(GTK_DIALOG(dialog), "Allow Session", 2);
    if (prompt->is_bash) gtk_dialog_add_button(GTK_DIALOG(dialog), "Allow Project", 3);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 600, prompt->is_ask ? 360 : 260);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(box, 16); gtk_widget_set_margin_bottom(box, 16); gtk_widget_set_margin_start(box, 16); gtk_widget_set_margin_end(box, 16);
    char *title = g_strdup_printf(prompt->is_ask ? "Claude asks a question" : "Claude wants to run %s", prompt->tool_name ? prompt->tool_name : "a tool");
    GtkWidget *heading = gtk_label_new(title); gtk_label_set_xalign(GTK_LABEL(heading), 0); gtk_widget_add_css_class(heading, "section-title");
    gtk_box_append(GTK_BOX(box), heading);
    GtkWidget *body = gtk_label_new(prompt->is_ask && prompt->question ? prompt->question : prompt->summary);
    gtk_label_set_xalign(GTK_LABEL(body), 0); gtk_label_set_wrap(GTK_LABEL(body), TRUE); gtk_widget_add_css_class(body, prompt->is_ask ? "message-text" : "tool");
    gtk_box_append(GTK_BOX(box), body);
    if (prompt->is_ask) {
        GtkWidget *entry = gtk_entry_new(); gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Answer");
        if (prompt->options && prompt->options->len > 0) gtk_editable_set_text(GTK_EDITABLE(entry), g_ptr_array_index(prompt->options, 0));
        gtk_widget_add_css_class(entry, "clarc-entry"); g_object_set_data(G_OBJECT(dialog), "answer-entry", entry); gtk_box_append(GTK_BOX(box), entry);
    }
    GtkWidget *note = gtk_label_new(prompt->is_bash ? "Allow Project persists this exact Bash command for the current project." : "Review this request before allowing it. Deny is used automatically if the dialog times out.");
    gtk_label_set_xalign(GTK_LABEL(note), 0); gtk_label_set_wrap(GTK_LABEL(note), TRUE); gtk_widget_add_css_class(note, "muted"); gtk_box_append(GTK_BOX(box), note);
    gtk_box_append(GTK_BOX(area), box);
    g_signal_connect(dialog, "response", G_CALLBACK(permission_dialog_response), prompt);
    gtk_window_present(GTK_WINDOW(dialog)); g_free(title); return G_SOURCE_REMOVE;
}

static char *hook_response_json(const char *decision, const char *reason) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b); json_builder_set_member_name(b, "hookSpecificOutput"); json_builder_begin_object(b);
    json_builder_set_member_name(b, "hookEventName"); json_builder_add_string_value(b, "PreToolUse");
    json_builder_set_member_name(b, "permissionDecision"); json_builder_add_string_value(b, decision);
    json_builder_set_member_name(b, "permissionDecisionReason"); json_builder_add_string_value(b, reason);
    json_builder_end_object(b); json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new(); JsonNode *root = json_builder_get_root(b); json_generator_set_root(gen, root);
    char *json = json_generator_to_data(gen, NULL); json_node_free(root); g_object_unref(gen); g_object_unref(b); return json;
}

static char *hook_response_json_ask(JsonObject *root, const char *answer) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b); json_builder_set_member_name(b, "hookSpecificOutput"); json_builder_begin_object(b);
    json_builder_set_member_name(b, "hookEventName"); json_builder_add_string_value(b, "PreToolUse");
    json_builder_set_member_name(b, "permissionDecision"); json_builder_add_string_value(b, "allow");
    json_builder_set_member_name(b, "permissionDecisionReason"); json_builder_add_string_value(b, "User answered question");
    json_builder_set_member_name(b, "updatedInput"); json_builder_begin_object(b);
    const char *question_text = "question";
    if (json_object_has_member(root, "tool_input")) {
        JsonObject *input = json_object_get_object_member(root, "tool_input");
        if (json_object_has_member(input, "questions")) {
            JsonArray *questions = json_object_get_array_member(input, "questions");
            json_builder_set_member_name(b, "questions"); json_builder_add_value(b, json_node_copy(json_object_get_member(input, "questions")));
            if (questions && json_array_get_length(questions) > 0) question_text = json_object_get_string_member_with_default(json_array_get_object_element(questions, 0), "question", "question");
        }
    }
    json_builder_set_member_name(b, "answers"); json_builder_begin_object(b); json_builder_set_member_name(b, question_text); json_builder_add_string_value(b, answer && *answer ? answer : ""); json_builder_end_object(b);
    json_builder_end_object(b); json_builder_end_object(b); json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new(); JsonNode *node = json_builder_get_root(b); json_generator_set_root(gen, node);
    char *json = json_generator_to_data(gen, NULL); json_node_free(node); g_object_unref(gen); g_object_unref(b); return json;
}

static gboolean validate_path(ClarcPermissionServer *server, const char *path) {
    char **parts = g_strsplit(path ? path : "", "/", -1); gboolean ok = FALSE;
    g_mutex_lock(&server->mutex);
    if (g_strv_length(parts) == 5 && g_strcmp0(parts[1], "hook") == 0 && g_strcmp0(parts[2], "pre-tool-use") == 0 && g_strcmp0(parts[3], server->secret) == 0 && g_strcmp0(parts[4], server->run_token) == 0) ok = TRUE;
    g_mutex_unlock(&server->mutex); g_strfreev(parts); return ok;
}

static void write_http(GOutputStream *out, const char *status, const char *body) {
    char *resp = g_strdup_printf("HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", status, strlen(body), body);
    g_output_stream_write_all(out, resp, strlen(resp), NULL, NULL, NULL); g_free(resp);
}

static gssize content_length_from_headers(const char *headers) {
    GRegex *re = g_regex_new("(?i)content-length:\\s*([0-9]+)", 0, 0, NULL); GMatchInfo *info = NULL; gssize len = 0;
    if (g_regex_match(re, headers, 0, &info)) { char *cap = g_match_info_fetch(info, 1); len = g_ascii_strtoll(cap, NULL, 10); g_free(cap); }
    g_match_info_free(info); g_regex_unref(re); return len;
}

static gboolean bash_project_allowed(ClarcPermissionServer *server, const char *command) {
    gboolean allowed = FALSE; g_mutex_lock(&server->mutex);
    if (server->project_key) {
        GHashTable *set = g_hash_table_lookup(server->bash_allowlists, server->project_key);
        allowed = set && g_hash_table_contains(set, command);
    }
    g_mutex_unlock(&server->mutex); return allowed;
}

static gpointer handle_connection_thread(gpointer user_data) {
    GSocketConnection *conn = user_data; ClarcPermissionServer *server = g_object_get_data(G_OBJECT(conn), "clarc-server");
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn)); GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    GString *req = g_string_new(NULL); char buf[4096]; gssize n; gssize body_len = -1; char *header_end = NULL;
    while ((n = g_input_stream_read(in, buf, sizeof(buf), NULL, NULL)) > 0) {
        g_string_append_len(req, buf, n); header_end = strstr(req->str, "\r\n\r\n");
        if (header_end && body_len < 0) body_len = content_length_from_headers(req->str);
        if (header_end && body_len >= 0 && (gssize)(req->len - ((header_end + 4) - req->str)) >= body_len) break;
        if (req->len > 1024 * 1024) break;
    }
    if (!header_end) { write_http(out, "400 Bad Request", "{\"error\":\"invalid request\"}"); goto done; }
    char **lines = g_strsplit(req->str, "\r\n", 2); char **first = g_strsplit(lines[0], " ", 3);
    if (g_strcmp0(first[0], "POST") != 0 || !validate_path(server, first[1])) { write_http(out, "403 Forbidden", "{\"error\":\"forbidden\"}"); g_strfreev(first); g_strfreev(lines); goto done; }
    char *body = g_strndup(header_end + 4, body_len > 0 ? (gsize)body_len : 0); JsonParser *parser = json_parser_new(); GError *error = NULL;
    if (!json_parser_load_from_data(parser, body, -1, &error)) { write_http(out, "400 Bad Request", "{\"error\":\"invalid json\"}"); g_clear_error(&error); g_object_unref(parser); g_free(body); g_strfreev(first); g_strfreev(lines); goto done; }
    JsonObject *root = json_node_get_object(json_parser_get_root(parser));
    const char *tool_name = json_object_get_string_member_with_default(root, "tool_name", "Tool"); const char *tool_use_id = json_object_get_string_member_with_default(root, "tool_use_id", ""); const char *session_id = json_object_get_string_member_with_default(root, "session_id", "");
    char *session_key = g_strdup_printf("%s\n%s", session_id, tool_name); g_mutex_lock(&server->mutex); gboolean session_allowed = *session_id && g_hash_table_contains(server->session_tool_allows, session_key); g_mutex_unlock(&server->mutex); g_free(session_key);
    if (session_allowed) { char *json = hook_response_json("allow", "Tool allowed for session by user"); write_http(out, "200 OK", json); g_free(json); g_object_unref(parser); g_free(body); g_strfreev(first); g_strfreev(lines); goto done; }
    if (g_strcmp0(tool_name, "Bash") == 0 && json_object_has_member(root, "tool_input")) {
        JsonObject *input = json_object_get_object_member(root, "tool_input"); const char *command = json_object_get_string_member_with_default(input, "command", "");
        if (clarc_permission_bash_is_safe_read_only(command)) { char *json = hook_response_json("allow", "Safe read-only command"); write_http(out, "200 OK", json); g_free(json); g_object_unref(parser); g_free(body); g_strfreev(first); g_strfreev(lines); goto done; }
        if (bash_project_allowed(server, command)) { char *json = hook_response_json("allow", "Bash command allowlisted for this project"); write_http(out, "200 OK", json); g_free(json); g_object_unref(parser); g_free(body); g_strfreev(first); g_strfreev(lines); goto done; }
    }
    PermissionPrompt *prompt = g_new0(PermissionPrompt, 1); prompt->server = server; prompt->tool_name = g_strdup(tool_name); prompt->tool_use_id = g_strdup(tool_use_id); prompt->session_id = g_strdup(session_id); prompt->summary = summarize_tool(root, tool_name); prompt->is_bash = g_strcmp0(tool_name, "Bash") == 0; prompt->is_ask = g_strcmp0(tool_name, "AskUserQuestion") == 0; if (prompt->is_bash) prompt->command = g_strdup(prompt->summary); if (prompt->is_ask) extract_ask(root, prompt); g_mutex_init(&prompt->mutex); g_cond_init(&prompt->cond);
    g_mutex_lock(&prompt->mutex); g_main_context_invoke(NULL, show_permission_dialog, prompt); gint64 deadline = g_get_monotonic_time() + (CLARC_PERMISSION_TIMEOUT_SECONDS * G_TIME_SPAN_SECOND); while (!prompt->completed) if (!g_cond_wait_until(&prompt->cond, &prompt->mutex, deadline)) break; PromptDecision decision = prompt->completed ? prompt->decision : PROMPT_DENY; char *answer = g_strdup(prompt->answer); g_mutex_unlock(&prompt->mutex);
    if (decision == PROMPT_ALLOW_SESSION && *session_id) { char *key = g_strdup_printf("%s\n%s", session_id, tool_name); g_mutex_lock(&server->mutex); g_hash_table_add(server->session_tool_allows, key); g_mutex_unlock(&server->mutex); }
    if (decision == PROMPT_ALLOW_PROJECT && prompt->is_bash && prompt->command) { g_mutex_lock(&server->mutex); const char *project = server->project_key && *server->project_key ? server->project_key : "default"; GHashTable *set = g_hash_table_lookup(server->bash_allowlists, project); if (!set) { set = new_string_set(); g_hash_table_replace(server->bash_allowlists, g_strdup(project), set); } g_hash_table_add(set, g_strdup(prompt->command)); persist_bash_allowlist_locked(server); g_mutex_unlock(&server->mutex); }
    char *json = NULL; if (prompt->is_ask && decision != PROMPT_DENY) json = hook_response_json_ask(root, answer); else json = hook_response_json(decision == PROMPT_DENY ? "deny" : "allow", decision == PROMPT_DENY ? "User denied or timed out" : "User approved"); write_http(out, "200 OK", json); g_free(json); g_free(answer); prompt_free(prompt); g_object_unref(parser); g_free(body); g_strfreev(first); g_strfreev(lines);
done:
    g_string_free(req, TRUE); g_io_stream_close(G_IO_STREAM(conn), NULL, NULL); g_object_unref(conn); return NULL;
}

static gboolean incoming_cb(GSocketService *service, GSocketConnection *connection, GObject *source_object, gpointer user_data) {
    (void)service; (void)source_object; ClarcPermissionServer *server = user_data; g_object_ref(connection); g_object_set_data(G_OBJECT(connection), "clarc-server", server); g_thread_unref(g_thread_new("clarc-permission-http", handle_connection_thread, connection)); return TRUE;
}

gboolean clarc_permission_server_start(ClarcPermissionServer *server, GError **error) {
    if (server->service) return TRUE;
    load_bash_allowlist(server);
    server->service = g_socket_service_new();
    for (guint16 port = 19836; port <= 19846; port++) {
        GError *local = NULL;
        if (g_socket_listener_add_inet_port(G_SOCKET_LISTENER(server->service), port, NULL, &local)) { server->port = port; g_signal_connect(server->service, "incoming", G_CALLBACK(incoming_cb), server); g_socket_service_start(server->service); return TRUE; }
        g_clear_error(&local);
    }
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_ADDRESS_IN_USE, "No available Clarc permission port in 19836-19846"); g_clear_object(&server->service); return FALSE;
}
