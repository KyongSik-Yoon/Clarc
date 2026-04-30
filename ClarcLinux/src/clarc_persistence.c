#include "clarc_persistence.h"
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <string.h>

#define APPLE_REFERENCE_UNIX_EPOCH 978307200.0

static char *refdate_to_iso8601(double ref) {
    GDateTime *dt = g_date_time_new_from_unix_utc((gint64)(ref + APPLE_REFERENCE_UNIX_EPOCH));
    char *out = g_date_time_format(dt, "%Y-%m-%dT%H:%M:%SZ");
    g_date_time_unref(dt);
    return out;
}

static double json_member_date_ref(JsonObject *obj, const char *member, double fallback) {
    if (!json_object_has_member(obj, member)) return fallback;
    JsonNode *node = json_object_get_member(obj, member);
    if (JSON_NODE_HOLDS_VALUE(node)) {
        GType value_type = json_node_get_value_type(node);
        if (value_type == G_TYPE_STRING) {
            const char *raw = json_node_get_string(node);
            GDateTime *dt = g_date_time_new_from_iso8601(raw, NULL);
            if (dt) {
                double ref = (double)g_date_time_to_unix(dt) - APPLE_REFERENCE_UNIX_EPOCH;
                g_date_time_unref(dt);
                return ref;
            }
        } else if (value_type == G_TYPE_DOUBLE || value_type == G_TYPE_INT64 || value_type == G_TYPE_INT) {
            return json_node_get_double(node);
        }
    }
    return fallback;
}

static gboolean ensure_dir(const char *path, GError **error) {
    if (g_mkdir_with_parents(path, 0700) == -1) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "mkdir %s failed: %s", path, g_strerror(errno));
        return FALSE;
    }
    return TRUE;
}

ClarcPersistence *clarc_persistence_new(void) {
    ClarcPersistence *p = g_new0(ClarcPersistence, 1);
    const char *data_home = g_get_user_data_dir();
    p->base_dir = g_build_filename(data_home, "Clarc", NULL);
    p->projects_path = g_build_filename(p->base_dir, "projects.json", NULL);
    g_mkdir_with_parents(p->base_dir, 0700);
    return p;
}

void clarc_persistence_free(ClarcPersistence *p) {
    if (!p) return;
    g_free(p->base_dir);
    g_free(p->projects_path);
    g_free(p);
}

static JsonNode *project_to_node(const ClarcProject *project) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id"); json_builder_add_string_value(b, project->id);
    json_builder_set_member_name(b, "name"); json_builder_add_string_value(b, project->name);
    json_builder_set_member_name(b, "path"); json_builder_add_string_value(b, project->path);
    if (project->github_repo) { json_builder_set_member_name(b, "gitHubRepo"); json_builder_add_string_value(b, project->github_repo); }
    if (project->last_session_id) { json_builder_set_member_name(b, "lastSessionId"); json_builder_add_string_value(b, project->last_session_id); }
    json_builder_end_object(b);
    JsonNode *node = json_builder_get_root(b);
    g_object_unref(b);
    return node;
}

gboolean clarc_persistence_save_projects(ClarcPersistence *p, GPtrArray *projects, GError **error) {
    if (!ensure_dir(p->base_dir, error)) return FALSE;
    JsonBuilder *b = json_builder_new();
    json_builder_begin_array(b);
    for (guint i = 0; i < projects->len; i++) {
        JsonNode *node = project_to_node(g_ptr_array_index(projects, i));
        json_builder_add_value(b, node);
    }
    json_builder_end_array(b);
    JsonGenerator *gen = json_generator_new();
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    json_generator_set_pretty(gen, TRUE);
    gboolean ok = json_generator_to_file(gen, p->projects_path, error);
    json_node_free(root);
    g_object_unref(gen);
    g_object_unref(b);
    return ok;
}

GPtrArray *clarc_persistence_load_projects(ClarcPersistence *p) {
    GPtrArray *projects = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_project_free);
    if (!g_file_test(p->projects_path, G_FILE_TEST_EXISTS)) return projects;
    JsonParser *parser = json_parser_new();
    GError *error = NULL;
    if (!json_parser_load_from_file(parser, p->projects_path, &error)) {
        g_warning("Could not load projects: %s", error->message);
        g_clear_error(&error); g_object_unref(parser); return projects;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!JSON_NODE_HOLDS_ARRAY(root)) { g_object_unref(parser); return projects; }
    JsonArray *array = json_node_get_array(root);
    for (guint i = 0; i < json_array_get_length(array); i++) {
        JsonObject *obj = json_array_get_object_element(array, i);
        const char *name = json_object_get_string_member_with_default(obj, "name", "Project");
        const char *path = json_object_get_string_member_with_default(obj, "path", g_get_home_dir());
        ClarcProject *project = clarc_project_new(name, path);
        if (json_object_has_member(obj, "id")) { g_free(project->id); project->id = g_strdup(json_object_get_string_member(obj, "id")); }
        if (json_object_has_member(obj, "gitHubRepo")) project->github_repo = g_strdup(json_object_get_string_member(obj, "gitHubRepo"));
        if (json_object_has_member(obj, "lastSessionId")) project->last_session_id = g_strdup(json_object_get_string_member(obj, "lastSessionId"));
        g_ptr_array_add(projects, project);
    }
    g_object_unref(parser);
    return projects;
}

static char *sessions_dir(ClarcPersistence *p, const char *project_id) {
    return g_build_filename(p->base_dir, "sessions", project_id, NULL);
}

static JsonNode *message_to_node(const ClarcMessage *m) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id"); json_builder_add_string_value(b, m->id);
    json_builder_set_member_name(b, "role"); json_builder_add_string_value(b, m->role);
    json_builder_set_member_name(b, "blocks");
    json_builder_begin_array(b);
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id"); json_builder_add_string_value(b, m->id);
    json_builder_set_member_name(b, "text"); json_builder_add_string_value(b, m->content ? m->content : "");
    json_builder_end_object(b);
    json_builder_end_array(b);
    json_builder_set_member_name(b, "isStreaming"); json_builder_add_boolean_value(b, FALSE);
    json_builder_set_member_name(b, "isResponseComplete"); json_builder_add_boolean_value(b, TRUE);
    json_builder_set_member_name(b, "timestamp"); char *ts = refdate_to_iso8601(m->timestamp_ref); json_builder_add_string_value(b, ts); g_free(ts);
    json_builder_set_member_name(b, "attachmentPaths"); json_builder_begin_array(b); json_builder_end_array(b);
    if (m->is_error) { json_builder_set_member_name(b, "isError"); json_builder_add_boolean_value(b, TRUE); }
    json_builder_end_object(b);
    JsonNode *node = json_builder_get_root(b); g_object_unref(b); return node;
}

gboolean clarc_persistence_save_session(ClarcPersistence *p, const ClarcSession *s, GError **error) {
    char *dir = sessions_dir(p, s->project_id);
    if (!ensure_dir(dir, error)) { g_free(dir); return FALSE; }
    char *path = g_build_filename(dir, s->id, NULL);
    char *json_path = g_strconcat(path, ".json", NULL);
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "id"); json_builder_add_string_value(b, s->id);
    if (s->claude_session_id) { json_builder_set_member_name(b, "claudeSessionId"); json_builder_add_string_value(b, s->claude_session_id); }
    json_builder_set_member_name(b, "projectId"); json_builder_add_string_value(b, s->project_id);
    json_builder_set_member_name(b, "title"); json_builder_add_string_value(b, s->title);
    json_builder_set_member_name(b, "messages"); json_builder_begin_array(b);
    for (guint i = 0; i < s->messages->len; i++) json_builder_add_value(b, message_to_node(g_ptr_array_index(s->messages, i)));
    json_builder_end_array(b);
    json_builder_set_member_name(b, "createdAt"); char *created = refdate_to_iso8601(s->created_at_ref); json_builder_add_string_value(b, created); g_free(created);
    json_builder_set_member_name(b, "updatedAt"); char *updated = refdate_to_iso8601(s->updated_at_ref); json_builder_add_string_value(b, updated); g_free(updated);
    json_builder_set_member_name(b, "isPinned"); json_builder_add_boolean_value(b, s->is_pinned);
    if (s->model) { json_builder_set_member_name(b, "model"); json_builder_add_string_value(b, s->model); }
    if (s->effort) { json_builder_set_member_name(b, "effort"); json_builder_add_string_value(b, s->effort); }
    if (s->permission_mode) { json_builder_set_member_name(b, "permissionMode"); json_builder_add_string_value(b, s->permission_mode); }
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new(); JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root); json_generator_set_pretty(gen, TRUE);
    gboolean ok = json_generator_to_file(gen, json_path, error);
    json_node_free(root); g_object_unref(gen); g_object_unref(b); g_free(json_path); g_free(path); g_free(dir);
    return ok;
}

GPtrArray *clarc_persistence_load_sessions(ClarcPersistence *p, const char *project_id) {
    GPtrArray *sessions = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_session_free);
    char *dir = sessions_dir(p, project_id);
    GDir *gdir = g_dir_open(dir, 0, NULL);
    if (!gdir) { g_free(dir); return sessions; }
    const char *name;
    while ((name = g_dir_read_name(gdir))) {
        if (!g_str_has_suffix(name, ".json")) continue;
        char *path = g_build_filename(dir, name, NULL);
        JsonParser *parser = json_parser_new();
        if (json_parser_load_from_file(parser, path, NULL)) {
            JsonObject *obj = json_node_get_object(json_parser_get_root(parser));
            ClarcSession *s = clarc_session_new(project_id, NULL, NULL, "default");
            if (json_object_has_member(obj, "id")) { g_free(s->id); s->id = g_strdup(json_object_get_string_member(obj, "id")); }
            if (json_object_has_member(obj, "claudeSessionId")) s->claude_session_id = g_strdup(json_object_get_string_member(obj, "claudeSessionId"));
            if (json_object_has_member(obj, "title")) { g_free(s->title); s->title = g_strdup(json_object_get_string_member(obj, "title")); }
            s->updated_at_ref = json_member_date_ref(obj, "updatedAt", s->updated_at_ref);
            s->created_at_ref = json_member_date_ref(obj, "createdAt", s->created_at_ref);
            if (json_object_has_member(obj, "messages")) {
                JsonArray *arr = json_object_get_array_member(obj, "messages");
                for (guint i = 0; i < json_array_get_length(arr); i++) {
                    JsonObject *mo = json_array_get_object_element(arr, i);
                    const char *role = json_object_get_string_member_with_default(mo, "role", "assistant");
                    GString *text = g_string_new("");
                    if (json_object_has_member(mo, "blocks")) {
                        JsonArray *blocks = json_object_get_array_member(mo, "blocks");
                        for (guint j = 0; j < json_array_get_length(blocks); j++) {
                            JsonObject *bo = json_array_get_object_element(blocks, j);
                            if (json_object_has_member(bo, "text")) {
                                if (text->len) g_string_append(text, "\n\n");
                                g_string_append(text, json_object_get_string_member(bo, "text"));
                            }
                        }
                    } else if (json_object_has_member(mo, "content")) g_string_append(text, json_object_get_string_member(mo, "content"));
                    ClarcMessage *m = clarc_message_new(role, text->str, json_object_get_boolean_member_with_default(mo, "isError", FALSE));
                    clarc_session_add_message(s, m);
                    g_string_free(text, TRUE);
                }
            }
            g_ptr_array_add(sessions, s);
        }
        g_object_unref(parser); g_free(path);
    }
    g_dir_close(gdir); g_free(dir);
    return sessions;
}

gboolean clarc_persistence_delete_session(ClarcPersistence *p, const char *project_id, const char *session_id, GError **error) {
    if (!p || !project_id || !*project_id || !session_id || !*session_id) return TRUE;
    char *dir = sessions_dir(p, project_id);
    char *base = g_build_filename(dir, session_id, NULL);
    char *path = g_strconcat(base, ".json", NULL);
    gboolean ok = TRUE;
    if (g_file_test(path, G_FILE_TEST_EXISTS) && g_remove(path) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "Failed to delete session %s: %s", session_id, g_strerror(errno));
        ok = FALSE;
    }
    g_free(path); g_free(base); g_free(dir);
    return ok;
}

static gboolean remove_tree(const char *path, GError **error) {
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir) {
        const char *name;
        while ((name = g_dir_read_name(dir))) {
            char *child = g_build_filename(path, name, NULL);
            gboolean ok = g_file_test(child, G_FILE_TEST_IS_DIR) ? remove_tree(child, error) : (g_remove(child) == 0);
            if (!ok) {
                if (error && !*error) g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "Failed to delete %s: %s", child, g_strerror(errno));
                g_free(child);
                g_dir_close(dir);
                return FALSE;
            }
            g_free(child);
        }
        g_dir_close(dir);
    } else if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
        return TRUE;
    } else {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Could not open %s for deletion", path);
        return FALSE;
    }
    if (g_rmdir(path) != 0 && g_file_test(path, G_FILE_TEST_EXISTS)) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "Failed to remove %s: %s", path, g_strerror(errno));
        return FALSE;
    }
    return TRUE;
}

gboolean clarc_persistence_delete_project_sessions(ClarcPersistence *p, const char *project_id, GError **error) {
    if (!p || !project_id || !*project_id) return TRUE;
    char *dir = sessions_dir(p, project_id);
    gboolean ok = remove_tree(dir, error);
    g_free(dir);
    return ok;
}
