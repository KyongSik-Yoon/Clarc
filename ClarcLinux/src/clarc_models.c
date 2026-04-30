#include "clarc_models.h"
#include <string.h>

#define APPLE_REFERENCE_UNIX_EPOCH 978307200.0

double clarc_now_reference_date(void) {
    return ((double)g_get_real_time() / 1000000.0) - APPLE_REFERENCE_UNIX_EPOCH;
}

char *clarc_new_uuid(void) {
#if GLIB_CHECK_VERSION(2,52,0)
    return g_uuid_string_random();
#else
    return g_strdup_printf("%08x-%04x-%04x-%04x-%012x", g_random_int(), g_random_int() & 0xffff, (g_random_int() & 0x0fff) | 0x4000, (g_random_int() & 0x3fff) | 0x8000, g_random_int());
#endif
}

ClarcProject *clarc_project_new(const char *name, const char *path) {
    ClarcProject *project = g_new0(ClarcProject, 1);
    project->id = clarc_new_uuid();
    project->name = g_strdup(name && *name ? name : "Untitled Project");
    project->path = g_strdup(path && *path ? path : g_get_home_dir());
    return project;
}

void clarc_project_free(ClarcProject *project) {
    if (!project) return;
    g_free(project->id);
    g_free(project->name);
    g_free(project->path);
    g_free(project->github_repo);
    g_free(project->last_session_id);
    g_free(project);
}

ClarcMessage *clarc_message_new(const char *role, const char *content, gboolean is_error) {
    ClarcMessage *message = g_new0(ClarcMessage, 1);
    message->id = clarc_new_uuid();
    message->role = g_strdup(role ? role : "assistant");
    message->content = g_strdup(content ? content : "");
    message->is_error = is_error;
    message->is_complete = TRUE;
    message->timestamp_ref = clarc_now_reference_date();
    return message;
}

void clarc_message_append(ClarcMessage *message, const char *text) {
    if (!message || !text || !*text) return;
    char *joined = g_strconcat(message->content ? message->content : "", text, NULL);
    g_free(message->content);
    message->content = joined;
}

void clarc_message_free(ClarcMessage *message) {
    if (!message) return;
    g_free(message->id);
    g_free(message->role);
    g_free(message->content);
    g_free(message);
}

ClarcSession *clarc_session_new(const char *project_id, const char *model, const char *effort, const char *permission_mode) {
    ClarcSession *session = g_new0(ClarcSession, 1);
    session->id = clarc_new_uuid();
    session->project_id = g_strdup(project_id);
    session->title = g_strdup("New Session");
    session->messages = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_message_free);
    session->created_at_ref = clarc_now_reference_date();
    session->updated_at_ref = session->created_at_ref;
    session->model = g_strdup(model);
    session->effort = g_strdup(effort);
    session->permission_mode = g_strdup(permission_mode ? permission_mode : "default");
    return session;
}

void clarc_session_add_message(ClarcSession *session, ClarcMessage *message) {
    if (!session || !message) return;
    g_ptr_array_add(session->messages, message);
    session->updated_at_ref = clarc_now_reference_date();
    if (g_strcmp0(session->title, "New Session") == 0 && g_strcmp0(message->role, "user") == 0 && message->content && *message->content) {
        g_free(session->title);
        if (g_utf8_strlen(message->content, -1) > 50) {
            const char *end = g_utf8_offset_to_pointer(message->content, 50);
            session->title = g_strdup_printf("%.*s...", (int)(end - message->content), message->content);
        } else {
            session->title = g_strdup(message->content);
        }
    }
}


char *clarc_session_copy_text(ClarcSession *session) {
    if (!session || !session->messages || session->messages->len == 0) return g_strdup("");
    GString *out = g_string_new("");
    for (guint i = 0; i < session->messages->len; i++) {
        ClarcMessage *message = g_ptr_array_index(session->messages, i);
        if (!message) continue;
        const char *role = g_strcmp0(message->role, "user") == 0 ? "Me" : "Claude";
        if (out->len > 0) g_string_append(out, "\n\n");
        g_string_append_printf(out, "[%s] %s", role, message->content ? message->content : "");
    }
    return g_string_free(out, FALSE);
}

void clarc_session_free(ClarcSession *session) {
    if (!session) return;
    g_free(session->id);
    g_free(session->claude_session_id);
    g_free(session->project_id);
    g_free(session->title);
    if (session->messages) g_ptr_array_unref(session->messages);
    g_free(session->model);
    g_free(session->effort);
    g_free(session->permission_mode);
    g_free(session);
}
