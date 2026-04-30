#include "clarc_service.h"
#include <json-glib/json-glib.h>
#include <signal.h>
#include <string.h>

struct _ClarcClaudeService {
    GSubprocess *process;
    GDataInputStream *stdout_stream;
    GOutputStream *stdin_stream;
    GCancellable *cancellable;
    ClarcTextCallback on_text;
    ClarcToolCallback on_tool;
    ClarcStatusCallback on_status;
    ClarcDoneCallback on_done;
    gpointer user_data;
    GString *active_tool_json;
    char *active_tool_id;
    char *active_tool_name;
    char *last_error_detail;
    gboolean saw_result;
    gboolean saw_json;
    gboolean current_assistant_streamed_text;
};

static char *shell_capture(const char *command) {
    char *out = NULL; char *err = NULL; int status = 0; GError *error = NULL;
    if (!g_spawn_command_line_sync(command, &out, &err, &status, &error)) {
        g_clear_error(&error); g_free(err); return NULL;
    }
    g_free(err);
    if (status != 0 || !out) { g_free(out); return NULL; }
    g_strstrip(out);
    if (!*out) { g_free(out); return NULL; }
    return out;
}

char *clarc_claude_find_binary(void) {
    const char *home = g_get_home_dir();
    const char *candidates[] = { "/usr/local/bin/claude", "/opt/homebrew/bin/claude", NULL, NULL, NULL };
    char *local = g_build_filename(home, ".local", "bin", "claude", NULL);
    char *npm = g_build_filename(home, ".npm-global", "bin", "claude", NULL);
    candidates[2] = local; candidates[3] = npm;
    for (int i = 0; candidates[i]; i++) {
        if (g_file_test(candidates[i], G_FILE_TEST_IS_EXECUTABLE)) {
            char *found = g_strdup(candidates[i]); g_free(local); g_free(npm); return found;
        }
    }
    g_free(local); g_free(npm);
    return shell_capture("sh -lc 'command -v claude'");
}

char *clarc_claude_check_version(void) {
    char *binary = clarc_claude_find_binary();
    if (!binary) return g_strdup("Claude CLI not found");
    char *quoted = g_shell_quote(binary);
    char *cmd = g_strdup_printf("%s --version 2>/dev/null", quoted);
    char *version = shell_capture(cmd);
    g_free(cmd); g_free(quoted); g_free(binary);
    return version ? version : g_strdup("Version check failed");
}

ClarcClaudeService *clarc_claude_service_new(void) {
    ClarcClaudeService *s = g_new0(ClarcClaudeService, 1);
    s->active_tool_json = g_string_new(NULL);
    return s;
}

void clarc_claude_cancel(ClarcClaudeService *s) {
    if (!s || !s->process) return;
    if (s->cancellable) g_cancellable_cancel(s->cancellable);
    if (g_subprocess_get_if_exited(s->process)) return;
    g_subprocess_send_signal(s->process, SIGINT);
}

gboolean clarc_claude_is_running(ClarcClaudeService *s) {
    return s && s->process && !g_subprocess_get_if_exited(s->process);
}

static void clear_process(ClarcClaudeService *s) {
    g_clear_object(&s->process);
    g_clear_object(&s->stdout_stream);
    g_clear_object(&s->cancellable);
    s->stdin_stream = NULL;
    g_string_truncate(s->active_tool_json, 0);
    g_clear_pointer(&s->active_tool_id, g_free);
    g_clear_pointer(&s->active_tool_name, g_free);
    g_clear_pointer(&s->last_error_detail, g_free);
    s->saw_result = FALSE;
    s->saw_json = FALSE;
    s->current_assistant_streamed_text = FALSE;
}

void clarc_claude_service_free(ClarcClaudeService *s) {
    if (!s) return;
    clarc_claude_cancel(s);
    clear_process(s);
    g_free(s->last_error_detail);
    g_free(s->active_tool_id);
    g_free(s->active_tool_name);
    if (s->active_tool_json) g_string_free(s->active_tool_json, TRUE);
    g_free(s);
}

static char *json_string_escape(const char *text) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b); json_builder_set_member_name(b, "x"); json_builder_add_string_value(b, text ? text : ""); json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new(); JsonNode *root = json_builder_get_root(b); json_generator_set_root(gen, root);
    char *raw = json_generator_to_data(gen, NULL);
    char *colon = strchr(raw, ':'); char *end = strrchr(raw, '}');
    char *value = NULL;
    if (colon && end && end > colon) { value = g_strndup(colon + 1, (gsize)(end - colon - 1)); g_strstrip(value); }
    json_node_free(root); g_object_unref(gen); g_object_unref(b); g_free(raw);
    return value ? value : g_strdup("\"\"");
}


static char *json_member_string(JsonObject *obj, const char *key) {
    if (!json_object_has_member(obj, key)) return NULL;
    JsonNode *node = json_object_get_member(obj, key);
    if (JSON_NODE_HOLDS_NULL(node)) return NULL;
    if (JSON_NODE_HOLDS_VALUE(node)) {
        GType t = json_node_get_value_type(node);
        if (t == G_TYPE_STRING) return g_strdup(json_node_get_string(node));
        if (t == G_TYPE_BOOLEAN) return g_strdup(json_node_get_boolean(node) ? "true" : "false");
        if (t == G_TYPE_INT64 || t == G_TYPE_INT || t == G_TYPE_DOUBLE) return g_strdup_printf("%.0f", json_node_get_double(node));
    }
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, node);
    char *raw = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    return raw;
}

static char *result_error_detail(JsonObject *root) {
    GString *detail = g_string_new("Claude error");
    const char *keys[] = { "subtype", "api_error_status", "terminal_reason", "stop_reason", "error", "message", "result", NULL };
    for (int i = 0; keys[i]; i++) {
        char *value = json_member_string(root, keys[i]);
        if (value && *value && g_strcmp0(value, "null") != 0) {
            if (detail->len > 0) g_string_append(detail, " · ");
            g_string_append_printf(detail, "%s=%s", keys[i], value);
        }
        g_free(value);
    }
    if (json_object_has_member(root, "permission_denials")) {
        JsonArray *arr = json_object_get_array_member(root, "permission_denials");
        if (arr && json_array_get_length(arr) > 0) g_string_append_printf(detail, " · permission_denials=%u", json_array_get_length(arr));
    }
    return g_string_free(detail, FALSE);
}

static void emit_status(ClarcClaudeService *s, const char *status, gboolean is_error) {
    if (s->on_status) s->on_status(status, is_error, s->user_data);
}

static char *truncate_one_line(const char *text, gsize max_chars) {
    if (!text) return g_strdup("");
    char *flat = g_strdup(text);
    for (char *p = flat; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    }
    g_strstrip(flat);
    if (g_utf8_strlen(flat, -1) <= (glong)max_chars) return flat;
    char *end = g_utf8_offset_to_pointer(flat, (glong)max_chars);
    char *shortened = g_strdup_printf("%.*s…", (int)(end - flat), flat);
    g_free(flat);
    return shortened;
}

static char *object_string_field(JsonObject *obj, const char *key) {
    if (!obj || !json_object_has_member(obj, key)) return NULL;
    JsonNode *node = json_object_get_member(obj, key);
    if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING) return NULL;
    return truncate_one_line(json_node_get_string(node), 180);
}

static char *summarize_known_tool_input(const char *tool_name, JsonObject *input) {
    if (g_strcmp0(tool_name, "Bash") == 0) {
        char *command = object_string_field(input, "command");
        char *description = object_string_field(input, "description");
        char *summary = NULL;
        if (command && description && *description) summary = g_strdup_printf("%s — `%s`", description, command);
        else if (command) summary = g_strdup_printf("`%s`", command);
        g_free(command); g_free(description);
        return summary;
    }

    if (g_strcmp0(tool_name, "Read") == 0 || g_strcmp0(tool_name, "Write") == 0 ||
        g_strcmp0(tool_name, "Edit") == 0 || g_strcmp0(tool_name, "MultiEdit") == 0) {
        char *path = object_string_field(input, "file_path");
        if (path) {
            char *summary = g_strdup_printf("file `%s`", path);
            g_free(path);
            return summary;
        }
    }

    if (g_strcmp0(tool_name, "Grep") == 0) {
        char *pattern = object_string_field(input, "pattern");
        char *path = object_string_field(input, "path");
        char *summary = NULL;
        if (pattern && path) summary = g_strdup_printf("pattern `%s` in `%s`", pattern, path);
        else if (pattern) summary = g_strdup_printf("pattern `%s`", pattern);
        g_free(pattern); g_free(path);
        return summary;
    }

    if (g_strcmp0(tool_name, "Glob") == 0) {
        char *pattern = object_string_field(input, "pattern");
        char *path = object_string_field(input, "path");
        char *summary = NULL;
        if (pattern && path) summary = g_strdup_printf("glob `%s` in `%s`", pattern, path);
        else if (pattern) summary = g_strdup_printf("glob `%s`", pattern);
        g_free(pattern); g_free(path);
        return summary;
    }

    if (g_strcmp0(tool_name, "LS") == 0) {
        char *path = object_string_field(input, "path");
        if (path) {
            char *summary = g_strdup_printf("path `%s`", path);
            g_free(path);
            return summary;
        }
    }

    if (g_strcmp0(tool_name, "TodoWrite") == 0 && json_object_has_member(input, "todos")) {
        JsonArray *todos = json_object_get_array_member(input, "todos");
        return g_strdup_printf("%u todo item%s", todos ? json_array_get_length(todos) : 0, todos && json_array_get_length(todos) == 1 ? "" : "s");
    }

    return NULL;
}

static char *summarize_generic_tool_input(JsonObject *input) {
    if (!input) return NULL;
    GList *members = json_object_get_members(input);
    GString *summary = g_string_new(NULL);
    guint count = 0;
    for (GList *l = members; l && count < 3; l = l->next) {
        const char *key = l->data;
        char *value = json_member_string(input, key);
        char *short_value = truncate_one_line(value, 80);
        if (summary->len > 0) g_string_append(summary, " · ");
        g_string_append_printf(summary, "%s=%s", key, short_value);
        g_free(short_value);
        g_free(value);
        count++;
    }
    g_list_free(members);
    if (summary->len == 0) {
        g_string_free(summary, TRUE);
        return NULL;
    }
    return g_string_free(summary, FALSE);
}

static char *summarize_tool_input(const char *tool_name, const char *json) {
    if (!json || !*json) return NULL;
    JsonParser *parser = json_parser_new();
    GError *error = NULL;
    if (!json_parser_load_from_data(parser, json, -1, &error)) {
        g_clear_error(&error);
        g_object_unref(parser);
        return truncate_one_line(json, 180);
    }
    JsonNode *root = json_parser_get_root(parser);
    JsonObject *input = JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
    char *summary = summarize_known_tool_input(tool_name, input);
    if (!summary) summary = summarize_generic_tool_input(input);
    g_object_unref(parser);
    return summary;
}

static void capture_tool_input_from_block(ClarcClaudeService *s, JsonObject *block) {
    if (!json_object_has_member(block, "input")) return;
    JsonGenerator *gen = json_generator_new();
    JsonNode *input = json_object_get_member(block, "input");
    json_generator_set_root(gen, input);
    char *raw = json_generator_to_data(gen, NULL);
    if (raw && g_strcmp0(raw, "{}") != 0) g_string_assign(s->active_tool_json, raw);
    g_free(raw);
    g_object_unref(gen);
}

static void emit_active_tool(ClarcClaudeService *s) {
    if (!s->active_tool_name) return;
    char *summary = summarize_tool_input(s->active_tool_name, s->active_tool_json->str);
    if (s->on_tool) s->on_tool(s->active_tool_name, s->active_tool_id, summary, s->user_data);
    g_free(summary);
    g_clear_pointer(&s->active_tool_id, g_free);
    g_clear_pointer(&s->active_tool_name, g_free);
    g_string_truncate(s->active_tool_json, 0);
}

static void parse_stream_event(ClarcClaudeService *s, JsonObject *event) {
    const char *type = json_object_get_string_member_with_default(event, "type", "");
    if (g_strcmp0(type, "message_start") == 0) {
        s->current_assistant_streamed_text = FALSE;
    } else if (g_strcmp0(type, "content_block_start") == 0 && json_object_has_member(event, "content_block")) {
        JsonObject *block = json_object_get_object_member(event, "content_block");
        const char *block_type = json_object_get_string_member_with_default(block, "type", "");
        if (g_strcmp0(block_type, "tool_use") == 0) {
            g_clear_pointer(&s->active_tool_id, g_free);
            g_clear_pointer(&s->active_tool_name, g_free);
            s->active_tool_id = g_strdup(json_object_get_string_member_with_default(block, "id", ""));
            s->active_tool_name = g_strdup(json_object_get_string_member_with_default(block, "name", "tool"));
            g_string_truncate(s->active_tool_json, 0);
            capture_tool_input_from_block(s, block);
        }
    } else if (g_strcmp0(type, "content_block_delta") == 0 && json_object_has_member(event, "delta")) {
        JsonObject *delta = json_object_get_object_member(event, "delta");
        const char *delta_type = json_object_get_string_member_with_default(delta, "type", "");
        if (g_strcmp0(delta_type, "text_delta") == 0 && json_object_has_member(delta, "text")) {
            s->current_assistant_streamed_text = TRUE;
            if (s->on_text) s->on_text(json_object_get_string_member(delta, "text"), s->user_data);
        } else if (g_strcmp0(delta_type, "input_json_delta") == 0 && json_object_has_member(delta, "partial_json")) {
            g_string_append(s->active_tool_json, json_object_get_string_member(delta, "partial_json"));
        }
    } else if (g_strcmp0(type, "content_block_stop") == 0) {
        emit_active_tool(s);
    }
}

static void parse_line(ClarcClaudeService *s, const char *line) {
    JsonParser *parser = json_parser_new();
    GError *error = NULL;
    if (!json_parser_load_from_data(parser, line, -1, &error)) {
        g_clear_error(&error);
        if (line && *line) {
            char *msg = g_strdup_printf("Claude CLI: %.240s", line);
            emit_status(s, msg, TRUE);
            g_free(msg);
        }
        g_object_unref(parser);
        return;
    }
    s->saw_json = TRUE;
    JsonObject *root = json_node_get_object(json_parser_get_root(parser));
    const char *type = json_object_get_string_member_with_default(root, "type", "");
    if (g_strcmp0(type, "system") == 0) {
        const char *model = json_object_get_string_member_with_default(root, "model", NULL);
        if (model) { char *msg = g_strdup_printf("Connected · %s", model); emit_status(s, msg, FALSE); g_free(msg); }
    } else if (g_strcmp0(type, "assistant") == 0 && json_object_has_member(root, "message")) {
        JsonObject *msg = json_object_get_object_member(root, "message");
        if (!s->current_assistant_streamed_text && json_object_has_member(msg, "content")) {
            JsonArray *content = json_object_get_array_member(msg, "content");
            for (guint i = 0; i < json_array_get_length(content); i++) {
                JsonObject *block = json_array_get_object_element(content, i);
                if (g_strcmp0(json_object_get_string_member_with_default(block, "type", ""), "text") == 0 && json_object_has_member(block, "text")) {
                    if (s->on_text) s->on_text(json_object_get_string_member(block, "text"), s->user_data);
                }
            }
        }
    } else if (g_strcmp0(type, "stream_event") == 0 && json_object_has_member(root, "event")) {
        parse_stream_event(s, json_object_get_object_member(root, "event"));
    } else if (g_strcmp0(type, "result") == 0) {
        s->saw_result = TRUE;
        const char *sid = json_object_get_string_member_with_default(root, "session_id", NULL);
        gboolean is_error = json_object_get_boolean_member_with_default(root, "is_error", FALSE);
        if (is_error) {
            g_free(s->last_error_detail);
            s->last_error_detail = result_error_detail(root);
            emit_status(s, s->last_error_detail, TRUE);
        }
        if (s->on_done) s->on_done(sid, is_error, s->user_data);
        if (s->stdin_stream) g_output_stream_close(s->stdin_stream, NULL, NULL);
    } else if (g_strcmp0(type, "rate_limit_event") == 0) {
        const char *status = json_object_get_string_member_with_default(root, "status", NULL);
        if (!status && json_object_has_member(root, "rate_limit_info")) {
            JsonObject *info = json_object_get_object_member(root, "rate_limit_info");
            status = json_object_get_string_member_with_default(info, "status", NULL);
        }
        if (status && g_strcmp0(status, "allowed") != 0) {
            char *msg = g_strdup_printf("Claude rate limit: %s", status);
            emit_status(s, msg, TRUE);
            g_free(msg);
        }
    }
    g_object_unref(parser);
}

void clarc_claude_service_parse_test_line(ClarcClaudeService *service, const char *line) {
    parse_line(service, line);
}

void clarc_claude_service_set_test_callbacks(ClarcClaudeService *service, ClarcTextCallback on_text, gpointer user_data) {
    if (!service) return;
    service->on_text = on_text;
    service->user_data = user_data;
}

void clarc_claude_service_set_test_tool_callback(ClarcClaudeService *service, ClarcToolCallback on_tool, gpointer user_data) {
    if (!service) return;
    service->on_tool = on_tool;
    service->user_data = user_data;
}

static void read_next_line(GObject *source, GAsyncResult *result, gpointer user_data) {
    ClarcClaudeService *s = user_data;
    GError *error = NULL; gsize len = 0;
    char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), result, &len, &error);
    if (error) { emit_status(s, error->message, TRUE); if (s->on_done && !s->saw_result) s->on_done(NULL, TRUE, s->user_data); g_clear_error(&error); clear_process(s); return; }
    if (!line) {
        if (!s->saw_result) {
            if (s->process) g_subprocess_wait(s->process, NULL, NULL);
            int status = s->process && g_subprocess_get_if_exited(s->process) ? g_subprocess_get_exit_status(s->process) : -1;
            char *msg = g_strdup_printf(s->saw_json ? "Claude stream ended without result (exit %d)" : "Claude exited before producing stream JSON (exit %d)", status);
            emit_status(s, msg, TRUE);
            g_free(msg);
            if (s->on_done) s->on_done(NULL, TRUE, s->user_data);
        } else {
            emit_status(s, "Idle", FALSE);
        }
        clear_process(s);
        return;
    }
    parse_line(s, line); g_free(line);
    if (s->stdout_stream) g_data_input_stream_read_line_async(s->stdout_stream, G_PRIORITY_DEFAULT, s->cancellable, read_next_line, s);
}

void clarc_claude_send(ClarcClaudeService *s,
                       const char *prompt,
                       const char *cwd,
                       const char *session_id,
                       const char *model,
                       const char *effort,
                       const char *permission_mode,
                       const char *hook_settings_path,
                       ClarcTextCallback on_text,
                       ClarcToolCallback on_tool,
                       ClarcStatusCallback on_status,
                       ClarcDoneCallback on_done,
                       gpointer user_data) {
    if (clarc_claude_is_running(s)) { emit_status(s, "A Claude stream is already running", TRUE); return; }
    s->on_text = on_text; s->on_tool = on_tool; s->on_status = on_status; s->on_done = on_done; s->user_data = user_data; s->saw_result = FALSE; s->saw_json = FALSE; s->current_assistant_streamed_text = FALSE;
    char *binary = clarc_claude_find_binary();
    if (!binary) { emit_status(s, "Could not find claude CLI in PATH", TRUE); return; }
    GPtrArray *args = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(args, g_strdup(binary));
    const char *base[] = { "-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose", "--include-partial-messages", NULL };
    for (int i = 0; base[i]; i++) g_ptr_array_add(args, g_strdup(base[i]));
    gboolean bypass = permission_mode && g_strcmp0(permission_mode, "bypassPermissions") == 0;
    if (permission_mode && *permission_mode && g_strcmp0(permission_mode, "default") != 0) { g_ptr_array_add(args, g_strdup("--permission-mode")); g_ptr_array_add(args, g_strdup(permission_mode)); }
    if (!bypass) {
        const char *safe = "Read,Glob,Grep,LS,TodoRead,TodoWrite,Agent,Task,TaskOutput,Notebook,NotebookEdit,WebSearch,WebFetch";
        g_ptr_array_add(args, g_strdup("--allowedTools")); g_ptr_array_add(args, g_strdup(safe));
        if (hook_settings_path && *hook_settings_path) { g_ptr_array_add(args, g_strdup("--settings")); g_ptr_array_add(args, g_strdup(hook_settings_path)); }
    }
    if (session_id && *session_id) { g_ptr_array_add(args, g_strdup("--resume")); g_ptr_array_add(args, g_strdup(session_id)); }
    if (model && *model) { g_ptr_array_add(args, g_strdup("--model")); g_ptr_array_add(args, g_strdup(model)); }
    if (effort && *effort && g_strcmp0(effort, "auto") != 0) { g_ptr_array_add(args, g_strdup("--effort")); g_ptr_array_add(args, g_strdup(effort)); }
    g_ptr_array_add(args, NULL);
    GSubprocessLauncher *launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
    if (cwd && *cwd) g_subprocess_launcher_set_cwd(launcher, cwd);
    GError *error = NULL;
    s->process = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)args->pdata, &error);
    g_object_unref(launcher); g_ptr_array_unref(args); g_free(binary);
    if (!s->process) { emit_status(s, error ? error->message : "Failed to spawn claude", TRUE); g_clear_error(&error); return; }
    s->stdin_stream = g_subprocess_get_stdin_pipe(s->process);
    GInputStream *stdout_pipe = g_subprocess_get_stdout_pipe(s->process);
    s->stdout_stream = g_data_input_stream_new(stdout_pipe);
    s->cancellable = g_cancellable_new();
    char *escaped = json_string_escape(prompt);
    char *input = g_strdup_printf("{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":%s}]}}\n", escaped);
    g_output_stream_write_all(s->stdin_stream, input, strlen(input), NULL, NULL, &error);
    if (error) { emit_status(s, error->message, TRUE); g_clear_error(&error); }
    g_free(input); g_free(escaped);
    emit_status(s, "Streaming…", FALSE);
    g_data_input_stream_read_line_async(s->stdout_stream, G_PRIORITY_DEFAULT, s->cancellable, read_next_line, s);
}
