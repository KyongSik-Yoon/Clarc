#include "clarc_models.h"
#include "clarc_markup.h"
#include "clarc_persistence.h"
#include "clarc_permission.h"
#include "clarc_prompt_context.h"
#include "clarc_project_tools.h"
#include "clarc_secret.h"
#include "clarc_service.h"
#include "clarc_terminal.h"
#include "clarc_theme.h"
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <string.h>
#ifdef CLARC_WITH_GTKSOURCEVIEW
#include <gtksourceview/gtksource.h>
#endif

typedef struct {
    GtkApplication *app;
    GtkWidget *window;
    GtkWidget *project_list;
    GtkWidget *session_list;
    GtkWidget *chat_scroll;
    GtkWidget *chat_box;
    GtkWidget *input;
    GtkWidget *send_button;
    GtkWidget *status_label;
    GtkWidget *completion_anchor;
    GtkWidget *content_split;
    GtkWidget *prompt_split;
    GtkWidget *terminal_pane;
    GtkWidget *model_combo;
    GtkWidget *effort_combo;
    GtkWidget *permission_combo;
    GtkWidget *path_label;
    GtkWidget *title_label;
    GtkWidget *diff_box;
    GtkWidget *git_status_label;
    GtkWidget *worktree_button;
    GtkWidget *worktree_popover;
    GtkWidget *worktree_popover_box;
    GtkWidget *completion_popover;
    GtkWidget *completion_box;
    GtkWidget *completion_scroll;
    ClarcPersistence *persistence;
    ClarcPermissionServer *permission;
    ClarcClaudeService *claude;
    GPtrArray *projects;
    GPtrArray *sessions;
    ClarcProject *current_project;
    ClarcSession *current_session;
    ClarcMessage *streaming_message;
    GtkWidget *streaming_content;
    guint scroll_idle_id;
    char *completion_first_replacement;
    int completion_first_start;
    int completion_first_end;
    int completion_selected_index;
    guint completion_count;
    guint completion_search_generation;
    gboolean suppress_completion;
    gboolean completion_suppressed_after_delete;
} App;

static const char *combo_text(GtkWidget *combo);
static void select_session(App *app, ClarcSession *session);
static void select_project(App *app, ClarcProject *project);
static void refresh_projects(App *app);
static void delete_chat_clicked(GtkButton *button, gpointer user_data);
static void rename_chat_clicked(GtkButton *button, gpointer user_data);
static void update_sidebar_selection(App *app);
static void attach_hover_action(GtkWidget *row, GtkWidget *action);
static gboolean completion_token_from_cursor(App *app, gboolean *is_slash, char **prefix_out, int *start_offset, int *end_offset);

typedef struct {
    App *app;
    char *project_id;
    char *session_id;
    char *title;
} DeleteSessionRequest;

typedef struct {
    App *app;
    ClarcSession *session;
    char *session_id;
} RenameSessionRequest;

typedef struct {
    App *app;
    char *project_id;
    char *name;
    char *path;
} RemoveProjectRequest;

typedef struct {
    App *app;
    char *replacement;
    char *value;
    int start_offset;
    int end_offset;
    gboolean is_at;
    gboolean is_dir;
} CompletionAction;

typedef struct {
    char *relative_path;
    int score;
} CompletionFileCandidate;

typedef struct {
    App *app;
    char *cwd;
    char *prefix;
    int start_offset;
    int end_offset;
    guint generation;
} CompletionSearchRequest;

static void delete_session_request_free(DeleteSessionRequest *request) {
    if (!request) return;
    g_free(request->project_id);
    g_free(request->session_id);
    g_free(request->title);
    g_free(request);
}

static void rename_session_request_free(RenameSessionRequest *request) {
    if (!request) return;
    g_free(request->session_id);
    g_free(request);
}

static void remove_project_request_free(RemoveProjectRequest *request) {
    if (!request) return;
    g_free(request->project_id);
    g_free(request->name);
    g_free(request->path);
    g_free(request);
}

static void completion_action_free(CompletionAction *action) {
    if (!action) return;
    g_free(action->replacement);
    g_free(action->value);
    g_free(action);
}

static void completion_file_candidate_free(CompletionFileCandidate *candidate) {
    if (!candidate) return;
    g_free(candidate->relative_path);
    g_free(candidate);
}

static void completion_search_request_free(CompletionSearchRequest *request) {
    if (!request) return;
    g_free(request->cwd);
    g_free(request->prefix);
    g_free(request);
}

static const char *log_field_string(const GLogField *fields, gsize n_fields, const char *key) {
    for (gsize i = 0; i < n_fields; i++) {
        if (g_strcmp0(fields[i].key, key) == 0 && fields[i].value) return fields[i].value;
    }
    return NULL;
}

static gboolean is_known_external_gtk_noise(const char *domain, const char *message) {
    if (!message) return FALSE;
    if (g_strcmp0(domain, "Gtk") == 0 &&
        strstr(message, "Theme parser error: gtk.css:") &&
        strstr(message, "Failed to import") &&
        (strstr(message, "/.config/gtk-4.0/libadwaita.css") || strstr(message, "/.config/gtk-4.0/libadwaita-tweaks.css"))) {
        return TRUE;
    }
    if (g_strcmp0(domain, "GLib-GObject") == 0 &&
        strstr(message, "signal 'button-press-event' is invalid for instance") &&
        (strstr(message, "GtkTextView") || strstr(message, "GtkText"))) {
        return TRUE;
    }
    if (g_strcmp0(domain, "Pango") == 0 &&
        strstr(message, "pango_layout_get_cursor_pos") &&
        strstr(message, "index >= 0 && index <= layout->length")) {
        return TRUE;
    }
    return FALSE;
}

static GLogWriterOutput clarc_log_writer(GLogLevelFlags log_level, const GLogField *fields, gsize n_fields, gpointer user_data) {
    (void)user_data;
    const char *domain = log_field_string(fields, n_fields, "GLIB_DOMAIN");
    const char *message = log_field_string(fields, n_fields, "MESSAGE");
    if (!g_getenv("CLARC_SHOW_GTK_NOISE") && is_known_external_gtk_noise(domain, message)) return G_LOG_WRITER_HANDLED;
    return g_log_writer_default(log_level, fields, n_fields, user_data);
}

static void set_status(App *app, const char *text, gboolean is_error) {
    gtk_label_set_text(GTK_LABEL(app->status_label), text ? text : "Idle");
    if (is_error) gtk_widget_add_css_class(app->status_label, "error"); else gtk_widget_remove_css_class(app->status_label, "error");
}

static GtkWidget *make_label(const char *text, const char *css) {
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_widget_add_css_class(label, css);
    return label;
}

static GtkWidget *make_aligned_button(const char *text, const char *css, float xalign) {
    GtkWidget *button = gtk_button_new();
    GtkWidget *label = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(label), xalign);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_button_set_child(GTK_BUTTON(button), label);
    if (css) gtk_widget_add_css_class(button, css);
    return button;
}

static GtkWidget *make_left_button(const char *text, const char *css) {
    return make_aligned_button(text, css, 0.0f);
}

static GtkWidget *make_center_button(const char *text, const char *css) {
    return make_aligned_button(text, css, 0.5f);
}

static void set_left_button_text(GtkWidget *button, const char *text) {
    if (!button) return;
    GtkWidget *child = gtk_button_get_child(GTK_BUTTON(button));
    if (GTK_IS_LABEL(child)) gtk_label_set_text(GTK_LABEL(child), text ? text : "");
}

static GtkWidget *make_markup_label(const char *markup, const char *css) {
    GtkWidget *label = make_label("", css);
    gtk_label_set_markup(GTK_LABEL(label), markup ? markup : "");
    return label;
}

static void clear_box(GtkWidget *box) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box))) gtk_box_remove(GTK_BOX(box), child);
}

static gboolean scroll_chat_to_bottom_idle(gpointer user_data) {
    App *app = user_data;
    app->scroll_idle_id = 0;
    if (!app->chat_scroll) return G_SOURCE_REMOVE;

    GtkAdjustment *adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(app->chat_scroll));
    if (!adjustment) return G_SOURCE_REMOVE;

    double upper = gtk_adjustment_get_upper(adjustment);
    double page_size = gtk_adjustment_get_page_size(adjustment);
    double lower = gtk_adjustment_get_lower(adjustment);
    gtk_adjustment_set_value(adjustment, MAX(lower, upper - page_size));
    return G_SOURCE_REMOVE;
}

static void schedule_chat_scroll_to_bottom(App *app) {
    if (!app || app->scroll_idle_id) return;
    app->scroll_idle_id = g_idle_add(scroll_chat_to_bottom_idle, app);
}

static char *strip_copy(const char *s) {
    char *copy = g_strdup(s ? s : "");
    return g_strstrip(copy);
}

static gboolean markdown_line_has_pipe_cells(const char *line) {
    if (!line) return FALSE;
    const char *pipe = strchr(line, '|');
    return pipe && strchr(pipe + 1, '|');
}

static gboolean markdown_is_table_separator(const char *line) {
    if (!markdown_line_has_pipe_cells(line)) return FALSE;
    gboolean saw_dash = FALSE;
    for (const char *p = line; *p; p++) {
        if (*p == '-') saw_dash = TRUE;
        else if (*p == '|' || *p == ':' || g_ascii_isspace(*p)) continue;
        else return FALSE;
    }
    return saw_dash;
}

static gboolean markdown_table_starts(char **lines, int i, gboolean in_code) {
    return !in_code && lines[i] && lines[i + 1] && markdown_line_has_pipe_cells(lines[i]) && markdown_is_table_separator(lines[i + 1]);
}

static GPtrArray *markdown_split_table_cells(const char *line) {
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

static GtkWidget *make_table_cell(const char *text, gboolean header) {
    char *escaped = g_markup_escape_text(text ? text : "", -1);
    char *markup = header ? g_strdup_printf("<b>%s</b>", escaped) : g_strdup(escaped);
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(label), markup);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_wrap(GTK_LABEL(label), FALSE);
    gtk_widget_add_css_class(label, "markdown-table-cell");
    if (header) gtk_widget_add_css_class(label, "markdown-table-header");
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_set_vexpand(label, FALSE);
    gtk_widget_set_valign(label, GTK_ALIGN_START);
    g_free(markup);
    g_free(escaped);
    return label;
}

static int append_markdown_table(GtkWidget *container, char **lines, int start) {
    GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
    GPtrArray *header = markdown_split_table_cells(lines[start]);
    guint columns = header->len;
    g_ptr_array_add(rows, header);

    int i = start + 2;
    for (; lines[i] && markdown_line_has_pipe_cells(lines[i]); i++) {
        GPtrArray *row = markdown_split_table_cells(lines[i]);
        columns = MAX(columns, row->len);
        g_ptr_array_add(rows, row);
    }

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(scroll, "markdown-table-scroll");
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, FALSE);
    gtk_widget_set_valign(scroll, GTK_ALIGN_START);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);

    GtkWidget *grid = gtk_grid_new();
    gtk_widget_add_css_class(grid, "markdown-table");
    gtk_widget_set_vexpand(grid, FALSE);
    gtk_widget_set_valign(grid, GTK_ALIGN_START);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 0);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 0);

    for (guint r = 0; r < rows->len; r++) {
        GPtrArray *row = g_ptr_array_index(rows, r);
        for (guint c = 0; c < columns; c++) {
            const char *cell = c < row->len ? g_ptr_array_index(row, c) : "";
            GtkWidget *label = make_table_cell(cell, r == 0);
            gtk_grid_attach(GTK_GRID(grid), label, (int)c, (int)r, 1, 1);
        }
    }

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), grid);
    gtk_box_append(GTK_BOX(container), scroll);
    g_ptr_array_unref(rows);
    return i;
}

static void append_markdown_text_block(GtkWidget *container, GString *block) {
    if (!block || block->len == 0) return;
    char *markup = clarc_markdown_to_pango(block->str);
    GtkWidget *label = make_markup_label(markup, "message-text");
    gtk_box_append(GTK_BOX(container), label);
    g_free(markup);
    g_string_truncate(block, 0);
}

static void render_markdown_widgets(GtkWidget *container, const char *text) {
    clear_box(container);
    if (!text || !*text) return;

    char **lines = g_strsplit(text, "\n", -1);
    GString *block = g_string_new(NULL);
    gboolean in_code = FALSE;
    for (int i = 0; lines[i]; i++) {
        const char *line = lines[i];
        if (g_str_has_prefix(line, "```")) in_code = !in_code;
        if (markdown_table_starts(lines, i, in_code)) {
            append_markdown_text_block(container, block);
            i = append_markdown_table(container, lines, i) - 1;
            continue;
        }
        if (block->len > 0) g_string_append_c(block, '\n');
        g_string_append(block, line);
    }
    append_markdown_text_block(container, block);
    g_string_free(block, TRUE);
    g_strfreev(lines);
}

static int message_bubble_max_chars(const char *text) {
    glong length = g_utf8_strlen(text ? text : "", -1);
    if (length <= 24) return 32;
    if (length <= 80) return 72;
    return 104;
}

static void constrain_message_content_width(GtkWidget *widget, int max_chars) {
    if (!widget) return;
    if (gtk_widget_has_css_class(widget, "markdown-table-scroll") || gtk_widget_has_css_class(widget, "markdown-table")) return;
    if (GTK_IS_LABEL(widget)) {
        gtk_label_set_wrap(GTK_LABEL(widget), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(widget), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_max_width_chars(GTK_LABEL(widget), max_chars);
        return;
    }

    GtkWidget *child = gtk_widget_get_first_child(widget);
    while (child) {
        constrain_message_content_width(child, max_chars);
        child = gtk_widget_get_next_sibling(child);
    }
}

static void copy_message_clicked(GtkButton *button, gpointer user_data) {
    (void)user_data;
    App *app = g_object_get_data(G_OBJECT(button), "app");
    ClarcMessage *message = g_object_get_data(G_OBJECT(button), "message");
    const char *text = message && message->content ? message->content : "";
    if (!*text) {
        set_status(app, "No message content to copy", FALSE);
        return;
    }
    GdkDisplay *display = app && app->window ? gtk_widget_get_display(app->window) : gtk_widget_get_display(GTK_WIDGET(button));
    GdkClipboard *clipboard = display ? gdk_display_get_clipboard(display) : NULL;
    if (clipboard) {
        gdk_clipboard_set_text(clipboard, text);
        set_status(app, "Message copied", FALSE);
    } else {
        set_status(app, "Clipboard unavailable", TRUE);
    }
}

static GtkWidget *make_message_copy_button(App *app, ClarcMessage *message) {
    GtkWidget *button = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(button, "message-copy-button");
    gtk_widget_set_focusable(button, FALSE);
    gtk_widget_set_halign(button, GTK_ALIGN_END);
    gtk_widget_set_valign(button, GTK_ALIGN_START);
    gtk_widget_set_margin_top(button, 13);
    gtk_widget_set_margin_end(button, 19);
    gtk_widget_set_tooltip_text(button, "Copy this message");
    g_object_set_data(G_OBJECT(button), "app", app);
    g_object_set_data(G_OBJECT(button), "message", message);
    g_signal_connect(button, "clicked", G_CALLBACK(copy_message_clicked), NULL);
    return button;
}

static void append_message_view(App *app, ClarcMessage *message) {
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_margin_top(outer, 3); gtk_widget_set_margin_bottom(outer, 3);
    gtk_widget_set_margin_start(outer, 8); gtk_widget_set_margin_end(outer, 8);
    GtkWidget *bubble = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(bubble, FALSE);
    gtk_widget_add_css_class(bubble, "bubble");
    if (message->is_error) gtk_widget_add_css_class(bubble, "bubble-error");
    else if (g_strcmp0(message->role, "user") == 0) gtk_widget_add_css_class(bubble, "bubble-user");
    else gtk_widget_add_css_class(bubble, "bubble-assistant");
    GtkWidget *role = make_label(g_strcmp0(message->role, "user") == 0 ? "You" : "Claude", "muted");
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(content, "message-content");
    gtk_widget_set_hexpand(content, FALSE);
    render_markdown_widgets(content, message->content ? message->content : "");
    constrain_message_content_width(content, message_bubble_max_chars(message->content));
    gtk_box_append(GTK_BOX(bubble), role);
    gtk_box_append(GTK_BOX(bubble), content);

    GtkWidget *bubble_overlay = gtk_overlay_new();
    gtk_widget_set_hexpand(bubble_overlay, FALSE);
    gtk_widget_set_vexpand(bubble_overlay, FALSE);
    gtk_overlay_set_child(GTK_OVERLAY(bubble_overlay), bubble);
    GtkWidget *copy_button = make_message_copy_button(app, message);
    gtk_overlay_add_overlay(GTK_OVERLAY(bubble_overlay), copy_button);
    attach_hover_action(bubble_overlay, copy_button);

    if (g_strcmp0(message->role, "user") == 0) {
        GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, TRUE);
        gtk_box_append(GTK_BOX(outer), spacer);
        gtk_box_append(GTK_BOX(outer), bubble_overlay);
    } else {
        gtk_box_append(GTK_BOX(outer), bubble_overlay);
    }
    gtk_box_append(GTK_BOX(app->chat_box), outer);
    app->streaming_content = content;
    schedule_chat_scroll_to_bottom(app);
}

static void refresh_chat(App *app) {
    clear_box(app->chat_box);
    if (!app->current_session) return;
    for (guint i = 0; i < app->current_session->messages->len; i++) append_message_view(app, g_ptr_array_index(app->current_session->messages, i));
    schedule_chat_scroll_to_bottom(app);
}

static void select_first_session_or_empty(App *app) {
    if (app->sessions && app->sessions->len > 0) select_session(app, g_ptr_array_index(app->sessions, 0));
    else {
        app->current_session = app->current_project ? clarc_session_new(app->current_project->id, combo_text(app->model_combo), combo_text(app->effort_combo), combo_text(app->permission_combo)) : NULL;
        gtk_label_set_text(GTK_LABEL(app->title_label), app->current_project ? "New Session" : "Clarc");
        refresh_chat(app);
        update_sidebar_selection(app);
    }
}

static void select_session(App *app, ClarcSession *session) {
    app->current_session = session;
    app->streaming_message = NULL;
    gtk_label_set_text(GTK_LABEL(app->title_label), session ? session->title : "New Session");
    refresh_chat(app);
    update_sidebar_selection(app);
}


static void update_row_selection(GtkWidget *list, const char *data_key, gpointer selected) {
    if (!list) return;
    for (GtkWidget *row = gtk_widget_get_first_child(list); row; row = gtk_widget_get_next_sibling(row)) {
        gpointer value = g_object_get_data(G_OBJECT(row), data_key);
        if (value && value == selected) gtk_widget_add_css_class(row, "selected-row");
        else gtk_widget_remove_css_class(row, "selected-row");
    }
}

static void update_sidebar_selection(App *app) {
    update_row_selection(app->project_list, "project", app->current_project);
    update_row_selection(app->session_list, "session", app->current_session);
}

static void row_hover_enter(GtkEventControllerMotion *controller, double x, double y, gpointer user_data) {
    (void)controller; (void)x; (void)y;
    GtkWidget *action = user_data;
    gtk_widget_set_opacity(action, 1.0);
    gtk_widget_set_sensitive(action, TRUE);
}

static void row_hover_leave(GtkEventControllerMotion *controller, gpointer user_data) {
    (void)controller;
    GtkWidget *action = user_data;
    gtk_widget_set_opacity(action, 0.0);
    gtk_widget_set_sensitive(action, FALSE);
}

static void attach_hover_action(GtkWidget *row, GtkWidget *action) {
    gtk_widget_set_opacity(action, 0.0);
    gtk_widget_set_sensitive(action, FALSE);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(row_hover_enter), action);
    g_signal_connect(motion, "leave", G_CALLBACK(row_hover_leave), action);
    gtk_widget_add_controller(row, motion);
}

static void session_button_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    ClarcSession *session = g_object_get_data(G_OBJECT(button), "session");
    select_session(app, session);
}

static gboolean session_is_listed(App *app, ClarcSession *session) {
    if (!app || !app->sessions || !session) return FALSE;
    for (guint i = 0; i < app->sessions->len; i++) {
        if (g_ptr_array_index(app->sessions, i) == session) return TRUE;
    }
    return FALSE;
}

static void append_session_row(App *app, ClarcSession *session) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(row, "session-row");
    g_object_set_data(G_OBJECT(row), "session", session);
    GtkWidget *button = make_left_button(session->title ? session->title : "New Session", "row-main");
    gtk_widget_set_hexpand(button, TRUE);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkWidget *rename_button = gtk_button_new_with_label("✎");
    gtk_widget_add_css_class(rename_button, "row-rename");
    GtkWidget *delete_button = gtk_button_new_with_label("−");
    gtk_widget_add_css_class(delete_button, "row-delete");
    gtk_box_append(GTK_BOX(actions), rename_button);
    gtk_box_append(GTK_BOX(actions), delete_button);

    g_object_set_data(G_OBJECT(button), "session", session);
    g_object_set_data(G_OBJECT(rename_button), "session", session);
    g_object_set_data(G_OBJECT(delete_button), "session", session);
    g_signal_connect(button, "clicked", G_CALLBACK(session_button_clicked), app);
    g_signal_connect(rename_button, "clicked", G_CALLBACK(rename_chat_clicked), app);
    g_signal_connect(delete_button, "clicked", G_CALLBACK(delete_chat_clicked), app);
    attach_hover_action(row, actions);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(row), actions);
    gtk_box_append(GTK_BOX(app->session_list), row);
}

static void rebuild_session_rows(App *app) {
    clear_box(app->session_list);
    if (!app->sessions) return;
    for (guint i = 0; i < app->sessions->len; i++) {
        append_session_row(app, g_ptr_array_index(app->sessions, i));
    }
    update_sidebar_selection(app);
}

static void refresh_sessions_real(App *app) {
    if (app->sessions) g_ptr_array_unref(app->sessions);
    app->sessions = app->current_project ? clarc_persistence_load_sessions(app->persistence, app->current_project->id) : g_ptr_array_new_with_free_func((GDestroyNotify)clarc_session_free);
    rebuild_session_rows(app);
}


static void rename_chat_response(GtkDialog *dialog, int response, gpointer user_data) {
    RenameSessionRequest *request = user_data;
    App *app = request->app;
    if (response == GTK_RESPONSE_ACCEPT) {
        GtkWidget *entry = g_object_get_data(G_OBJECT(dialog), "title-entry");
        const char *raw = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : NULL;
        char *trimmed = g_strdup(raw ? raw : "");
        g_strstrip(trimmed);
        if (!*trimmed) {
            set_status(app, "Session name cannot be empty", TRUE);
            g_free(trimmed);
            return;
        }
        if (!request->session || !session_is_listed(app, request->session) || g_strcmp0(request->session->id, request->session_id) != 0) {
            set_status(app, "Chat no longer exists", TRUE);
            g_free(trimmed);
        } else {
            g_free(request->session->title);
            request->session->title = trimmed;
            request->session->updated_at_ref = clarc_now_reference_date();
            GError *error = NULL;
            if (!clarc_persistence_save_session(app->persistence, request->session, &error)) {
                set_status(app, error ? error->message : "Could not rename chat", TRUE);
                g_clear_error(&error);
            } else {
                if (app->current_session == request->session) gtk_label_set_text(GTK_LABEL(app->title_label), request->session->title);
                rebuild_session_rows(app);
                set_status(app, "Chat renamed", FALSE);
            }
        }
    }
    rename_session_request_free(request);
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static void rename_chat_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    ClarcSession *session = g_object_get_data(G_OBJECT(button), "session");
    if (!session) session = app->current_session;
    if (!session || !app->current_project) { set_status(app, "No chat selected", TRUE); return; }

    GtkWidget *dialog = gtk_dialog_new_with_buttons("Rename Chat", GTK_WINDOW(app->window), GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Rename", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *cancel_button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    GtkWidget *rename_button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    GtkWidget *action_area = cancel_button ? gtk_widget_get_parent(cancel_button) : NULL;
    if (action_area) {
        gtk_widget_set_halign(action_area, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(action_area, TRUE);
    }
    if (cancel_button) gtk_widget_set_size_request(cancel_button, 128, -1);
    if (rename_button) gtk_widget_set_size_request(rename_button, 128, -1);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(box, 16); gtk_widget_set_margin_bottom(box, 16); gtk_widget_set_margin_start(box, 16); gtk_widget_set_margin_end(box, 16);
    GtkWidget *label = make_label("Session name", "message-text");
    GtkWidget *entry = gtk_entry_new();
    gtk_widget_add_css_class(entry, "clarc-entry");
    gtk_editable_set_text(GTK_EDITABLE(entry), session->title ? session->title : "New Session");
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
    g_object_set_data(G_OBJECT(dialog), "title-entry", entry);
    gtk_box_append(GTK_BOX(box), label);
    gtk_box_append(GTK_BOX(box), entry);
    gtk_box_append(GTK_BOX(area), box);

    RenameSessionRequest *request = g_new0(RenameSessionRequest, 1);
    request->app = app;
    request->session = session;
    request->session_id = g_strdup(session->id);
    g_signal_connect(dialog, "response", G_CALLBACK(rename_chat_response), request);
    gtk_window_present(GTK_WINDOW(dialog));
    gtk_widget_grab_focus(entry);
}

static void delete_chat_response(GtkDialog *dialog, int response, gpointer user_data) {
    DeleteSessionRequest *request = user_data;
    App *app = request->app;
    if (response == GTK_RESPONSE_ACCEPT && request->project_id && request->session_id) {
        GError *error = NULL;
        gboolean deleted_current = app->current_session && g_strcmp0(app->current_session->id, request->session_id) == 0;
        if (!clarc_persistence_delete_session(app->persistence, request->project_id, request->session_id, &error)) {
            set_status(app, error ? error->message : "Could not delete chat", TRUE);
            g_clear_error(&error);
        } else {
            set_status(app, "Chat deleted", FALSE);
            if (app->current_project && g_strcmp0(app->current_project->id, request->project_id) == 0) {
                refresh_sessions_real(app);
                if (deleted_current) select_first_session_or_empty(app);
            }
        }
    }
    delete_session_request_free(request);
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static void delete_chat_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    ClarcSession *session = g_object_get_data(G_OBJECT(button), "session");
    if (!session) session = app->current_session;
    if (!session || !app->current_project) { set_status(app, "No chat selected", TRUE); return; }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Delete Chat", GTK_WINDOW(app->window), GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Delete", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    DeleteSessionRequest *request = g_new0(DeleteSessionRequest, 1);
    request->app = app;
    request->project_id = g_strdup(session->project_id ? session->project_id : app->current_project->id);
    request->session_id = g_strdup(session->id);
    request->title = g_strdup(session->title ? session->title : "New Session");
    char *text = g_strdup_printf("Delete this saved chat?\n\n%s\n\nThis removes only Clarc's saved conversation JSON, not your project files.", request->title);
    GtkWidget *label = make_label(text, "message-text");
    gtk_widget_set_margin_top(label, 16); gtk_widget_set_margin_bottom(label, 16); gtk_widget_set_margin_start(label, 16); gtk_widget_set_margin_end(label, 16);
    gtk_box_append(GTK_BOX(area), label);
    g_free(text);
    g_signal_connect(dialog, "response", G_CALLBACK(delete_chat_response), request);
    gtk_window_present(GTK_WINDOW(dialog));
}

static gboolean find_project_index_by_id(App *app, const char *project_id, guint *index_out) {
    if (!app || !app->projects || !project_id) return FALSE;
    for (guint i = 0; i < app->projects->len; i++) {
        ClarcProject *project = g_ptr_array_index(app->projects, i);
        if (project && g_strcmp0(project->id, project_id) == 0) {
            if (index_out) *index_out = i;
            return TRUE;
        }
    }
    return FALSE;
}

static void clear_current_project_view(App *app) {
    app->current_project = NULL;
    app->current_session = NULL;
    if (app->sessions) { g_ptr_array_unref(app->sessions); app->sessions = NULL; }
    clear_box(app->session_list);
    clear_box(app->chat_box);
    if (app->diff_box) clear_box(app->diff_box);
    if (app->worktree_popover_box) clear_box(app->worktree_popover_box);
    if (app->worktree_button) gtk_widget_set_visible(app->worktree_button, FALSE);
    gtk_label_set_text(GTK_LABEL(app->title_label), "Clarc");
    gtk_label_set_text(GTK_LABEL(app->path_label), "No project");
    gtk_label_set_text(GTK_LABEL(app->git_status_label), "Git status");
}

static void remove_project_response(GtkDialog *dialog, int response, gpointer user_data) {
    RemoveProjectRequest *request = user_data;
    App *app = request->app;
    if (response == GTK_RESPONSE_ACCEPT && request->project_id) {
        guint index = 0;
        GError *error = NULL;
        gboolean removed_current = app->current_project && g_strcmp0(app->current_project->id, request->project_id) == 0;
        if (!find_project_index_by_id(app, request->project_id, &index)) {
            set_status(app, "No project selected", TRUE);
        } else if (!clarc_persistence_delete_project_sessions(app->persistence, request->project_id, &error)) {
            set_status(app, error ? error->message : "Could not delete project sessions", TRUE);
            g_clear_error(&error);
        } else {
            if (removed_current) {
                if (app->sessions) { g_ptr_array_unref(app->sessions); app->sessions = NULL; }
                app->current_project = NULL;
                app->current_session = NULL;
            }
            g_ptr_array_remove_index(app->projects, index);
            if (!clarc_persistence_save_projects(app->persistence, app->projects, &error)) {
                set_status(app, error ? error->message : "Could not save projects", TRUE);
                g_clear_error(&error);
            } else {
                char *status = g_strdup_printf("Removed project: %s", request->name ? request->name : "project");
                set_status(app, status, FALSE);
                g_free(status);
            }
            refresh_projects(app);
            if (removed_current) {
                if (app->projects->len > 0) select_project(app, g_ptr_array_index(app->projects, 0));
                else clear_current_project_view(app);
            }
        }
    }
    remove_project_request_free(request);
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static void remove_project_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    ClarcProject *project = g_object_get_data(G_OBJECT(button), "project");
    if (!project) project = app->current_project;
    if (!project) { set_status(app, "No project selected", TRUE); return; }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Remove Project", GTK_WINDOW(app->window), GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Remove", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    RemoveProjectRequest *request = g_new0(RemoveProjectRequest, 1);
    request->app = app;
    request->project_id = g_strdup(project->id);
    request->name = g_strdup(project->name ? project->name : "Project");
    request->path = g_strdup(project->path ? project->path : "");
    char *text = g_strdup_printf("Remove this project from Clarc?\n\n%s\n%s\n\nThis removes Clarc's saved project entry and its saved chats. It does not delete files from disk.", request->name, request->path);
    GtkWidget *label = make_label(text, "message-text");
    gtk_widget_set_margin_top(label, 16); gtk_widget_set_margin_bottom(label, 16); gtk_widget_set_margin_start(label, 16); gtk_widget_set_margin_end(label, 16);
    gtk_box_append(GTK_BOX(area), label);
    g_free(text);
    g_signal_connect(dialog, "response", G_CALLBACK(remove_project_response), request);
    gtk_window_present(GTK_WINDOW(dialog));
}

static void refresh_project_tools(App *app);

static void select_project(App *app, ClarcProject *project) {
    app->current_project = project;
    gtk_label_set_text(GTK_LABEL(app->path_label), project ? project->path : "No project");
    gtk_label_set_text(GTK_LABEL(app->title_label), project ? project->name : "Clarc");
    refresh_sessions_real(app);
    refresh_project_tools(app);
    if (app->sessions->len > 0) select_session(app, g_ptr_array_index(app->sessions, 0));
    else {
        app->current_session = project ? clarc_session_new(project->id, combo_text(app->model_combo), combo_text(app->effort_combo), combo_text(app->permission_combo)) : NULL;
        refresh_chat(app);
        update_sidebar_selection(app);
    }
}

static void project_button_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    ClarcProject *project = g_object_get_data(G_OBJECT(button), "project");
    select_project(app, project);
}

static void refresh_projects(App *app) {
    clear_box(app->project_list);
    for (guint i = 0; i < app->projects->len; i++) {
        ClarcProject *p = g_ptr_array_index(app->projects, i);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_add_css_class(row, "project-row");
        g_object_set_data(G_OBJECT(row), "project", p);
        GtkWidget *button = make_left_button(p->name, "row-main");
        gtk_widget_set_hexpand(button, TRUE);
        GtkWidget *remove_button = gtk_button_new_with_label("−");
        gtk_widget_add_css_class(remove_button, "row-delete");
        g_object_set_data(G_OBJECT(button), "project", p);
        g_object_set_data(G_OBJECT(remove_button), "project", p);
        g_signal_connect(button, "clicked", G_CALLBACK(project_button_clicked), app);
        g_signal_connect(remove_button, "clicked", G_CALLBACK(remove_project_clicked), app);
        attach_hover_action(row, remove_button);
        gtk_box_append(GTK_BOX(row), button);
        gtk_box_append(GTK_BOX(row), remove_button);
        gtk_box_append(GTK_BOX(app->project_list), row);
    }
    update_sidebar_selection(app);
}

static const char *combo_text(GtkWidget *combo) {
    return gtk_string_list_get_string(GTK_STRING_LIST(gtk_drop_down_get_model(GTK_DROP_DOWN(combo))), gtk_drop_down_get_selected(GTK_DROP_DOWN(combo)));
}

static gboolean string_paths_equal(const char *a, const char *b) {
    if (!a || !b) return FALSE;
    char *ca = g_canonicalize_filename(a, NULL);
    char *cb = g_canonicalize_filename(b, NULL);
    gboolean equal = g_strcmp0(ca, cb) == 0;
    g_free(ca);
    g_free(cb);
    return equal;
}

static char *worktree_short_name(const ClarcGitWorktree *worktree) {
    if (!worktree) return g_strdup("worktree");
    if (worktree->branch && *worktree->branch) return g_strdup(worktree->branch);
    if (worktree->is_detached) return g_strdup("detached");
    if (worktree->path && *worktree->path) return g_path_get_basename(worktree->path);
    return g_strdup("worktree");
}

static void worktree_row_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data;
    const char *path = g_object_get_data(G_OBJECT(button), "worktree-path");
    if (!app || !app->current_project || !path || !*path) return;
    if (app->worktree_popover) gtk_popover_popdown(GTK_POPOVER(app->worktree_popover));
    if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
        set_status(app, "Worktree folder no longer exists", TRUE);
        return;
    }
    if (string_paths_equal(app->current_project->path, path)) {
        set_status(app, "Already on this worktree", FALSE);
        return;
    }

    g_free(app->current_project->path);
    app->current_project->path = g_strdup(path);
    gtk_label_set_text(GTK_LABEL(app->path_label), app->current_project->path);

    GError *error = NULL;
    if (!clarc_persistence_save_projects(app->persistence, app->projects, &error)) {
        set_status(app, error ? error->message : "Could not save selected worktree", TRUE);
        g_clear_error(&error);
    } else {
        char *base = g_path_get_basename(path);
        char *status = g_strdup_printf("Switched worktree: %s", base);
        set_status(app, status, FALSE);
        g_free(status);
        g_free(base);
    }
    refresh_project_tools(app);
}

static GtkWidget *worktree_popover_row_new(App *app, const ClarcGitWorktree *worktree) {
    GtkWidget *button = gtk_button_new();
    gtk_widget_add_css_class(button, "worktree-choice");
    if (worktree->is_current) gtk_widget_add_css_class(button, "selected-row");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    char *title_text = worktree_short_name(worktree);
    GtkWidget *title = make_label(title_text, "worktree-title");
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_label_set_wrap(GTK_LABEL(title), FALSE);
    GtkWidget *path = make_label(worktree->path ? worktree->path : "", "worktree-path");
    gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_wrap(GTK_LABEL(path), FALSE);
    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), path);
    gtk_button_set_child(GTK_BUTTON(button), box);

    gtk_widget_set_tooltip_text(button, worktree->path ? worktree->path : "");
    g_object_set_data_full(G_OBJECT(button), "worktree-path", g_strdup(worktree->path), g_free);
    g_signal_connect(button, "clicked", G_CALLBACK(worktree_row_clicked), app);
    g_free(title_text);
    return button;
}

static void refresh_worktrees(App *app) {
    if (!app->worktree_button || !app->worktree_popover_box) return;
    clear_box(app->worktree_popover_box);
    gtk_widget_set_visible(app->worktree_button, FALSE);
    if (!app->current_project || !app->current_project->path) return;

    GPtrArray *worktrees = clarc_git_worktrees_read(app->current_project->path);
    if (!worktrees || worktrees->len == 0) {
        if (worktrees) g_ptr_array_unref(worktrees);
        return;
    }

    ClarcGitWorktree *current = NULL;
    for (guint i = 0; i < worktrees->len; i++) {
        ClarcGitWorktree *worktree = g_ptr_array_index(worktrees, i);
        if (worktree->is_current) current = worktree;
    }
    if (!current && worktrees->len > 0) current = g_ptr_array_index(worktrees, 0);

    char *short_name = worktree_short_name(current);
    char *button_text = g_strdup_printf("Worktree: %s", short_name);
    set_left_button_text(app->worktree_button, button_text);
    gtk_widget_set_tooltip_text(app->worktree_button, current && current->path ? current->path : "");
    gtk_widget_set_visible(app->worktree_button, TRUE);

    gtk_box_append(GTK_BOX(app->worktree_popover_box), make_label("WORKTREES", "section-title"));
    for (guint i = 0; i < worktrees->len; i++) {
        gtk_box_append(GTK_BOX(app->worktree_popover_box), worktree_popover_row_new(app, g_ptr_array_index(worktrees, i)));
    }
    g_free(button_text);
    g_free(short_name);
    g_ptr_array_unref(worktrees);
}

static void worktree_menu_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    App *app = user_data;
    if (!app || !app->worktree_popover) return;
    refresh_worktrees(app);
    gtk_popover_popup(GTK_POPOVER(app->worktree_popover));
}

static void on_text(const char *text, gpointer user_data) {
    App *app = user_data;
    if (!app->streaming_message) {
        app->streaming_message = clarc_message_new("assistant", "", FALSE);
        clarc_session_add_message(app->current_session, app->streaming_message);
        append_message_view(app, app->streaming_message);
    }
    clarc_message_append(app->streaming_message, text);
    if (app->streaming_content) {
        render_markdown_widgets(app->streaming_content, app->streaming_message->content);
        constrain_message_content_width(app->streaming_content, message_bubble_max_chars(app->streaming_message->content));
    }
    schedule_chat_scroll_to_bottom(app);
}


static void add_error_bubble(App *app, const char *text) {
    if (!app || !app->current_session || !text || !*text) return;
    ClarcMessage *msg = clarc_message_new("assistant", text, TRUE);
    clarc_session_add_message(app->current_session, msg);
    append_message_view(app, msg);
}

static void on_tool(const char *tool_name, const char *tool_id, const char *summary, gpointer user_data) {
    App *app = user_data;
    char *msg = NULL;
    if (summary && *summary) {
        msg = g_strdup_printf("Tool: %s — %s (%s)\n", tool_name ? tool_name : "tool", summary, tool_id ? tool_id : "");
    } else {
        msg = g_strdup_printf("Tool: %s (%s)\n", tool_name ? tool_name : "tool", tool_id ? tool_id : "");
    }
    on_text(msg, user_data);
    g_free(msg);
    set_status(app, "Waiting for tool result…", FALSE);
}

static void on_status_cb(const char *status, gboolean is_error, gpointer user_data) {
    App *app = user_data;
    set_status(app, status, is_error);
    if (is_error && status && (g_str_has_prefix(status, "Claude error") || g_str_has_prefix(status, "Claude CLI") || g_str_has_prefix(status, "Claude stream") || g_str_has_prefix(status, "Claude exited") || g_str_has_prefix(status, "Could not find claude"))) {
        add_error_bubble(app, status);
    }
}

static void on_done(const char *session_id, gboolean is_error, gpointer user_data) {
    App *app = user_data;
    if (app->current_session) {
        if (!is_error && session_id && *session_id) {
            g_free(app->current_session->claude_session_id);
            app->current_session->claude_session_id = g_strdup(session_id);
        } else if (is_error) {
            const char *current = gtk_label_get_text(GTK_LABEL(app->status_label));
            if (current && g_str_has_prefix(current, "Claude CLI: No conversation found with session ID")) {
                g_clear_pointer(&app->current_session->claude_session_id, g_free);
            }
        }
    }
    if (app->current_session) {
        app->current_session->updated_at_ref = clarc_now_reference_date();
        clarc_persistence_save_session(app->persistence, app->current_session, NULL);
    }
    app->streaming_message = NULL;
    gtk_widget_set_sensitive(app->send_button, TRUE);
    if (is_error) {
        const char *current = gtk_label_get_text(GTK_LABEL(app->status_label));
        if (!current || !*current || g_strcmp0(current, "Streaming…") == 0 || g_strcmp0(current, "Starting Claude…") == 0) {
            set_status(app, "Claude finished with error", TRUE);
            add_error_bubble(app, "Claude finished with error, but the CLI did not provide details.");
        }
    } else {
        set_status(app, "Complete", FALSE);
    }
}

static const char *diff_status_label(const char *status) {
    if (!status || !*status) return "?";
    switch (status[0]) {
        case 'A': return "A";
        case 'D': return "D";
        case 'M': return "M";
        case 'R': return "R";
        case 'C': return "C";
        default: return status;
    }
}

static const char *diff_status_class(const char *status) {
    if (!status || !*status) return "diff-status-other";
    switch (status[0]) {
        case 'A': return "diff-status-added";
        case 'D': return "diff-status-deleted";
        case 'M': return "diff-status-modified";
        case 'R':
        case 'C': return "diff-status-renamed";
        default: return "diff-status-other";
    }
}

typedef struct {
    App *app;
    char *base;
    char *path;
    char *old_path;
    char *status;
    gboolean loaded;
} DiffFileView;

static void diff_file_view_free(DiffFileView *view) {
    if (!view) return;
    g_free(view->base);
    g_free(view->path);
    g_free(view->old_path);
    g_free(view->status);
    g_free(view);
}

static const char *diff_language_for_path(const char *path) {
    const char *ext = path ? strrchr(path, '.') : NULL;
    if (!ext) return "text";
    if (g_strcmp0(ext, ".kt") == 0 || g_strcmp0(ext, ".kts") == 0) return "Kotlin";
    if (g_strcmp0(ext, ".java") == 0) return "Java";
    if (g_strcmp0(ext, ".c") == 0) return "C";
    if (g_strcmp0(ext, ".h") == 0) return "C header";
    if (g_strcmp0(ext, ".cpp") == 0 || g_strcmp0(ext, ".cc") == 0 || g_strcmp0(ext, ".hpp") == 0) return "C++";
    if (g_strcmp0(ext, ".rs") == 0) return "Rust";
    if (g_strcmp0(ext, ".swift") == 0) return "Swift";
    if (g_strcmp0(ext, ".js") == 0 || g_strcmp0(ext, ".jsx") == 0) return "JavaScript";
    if (g_strcmp0(ext, ".ts") == 0 || g_strcmp0(ext, ".tsx") == 0) return "TypeScript";
    if (g_strcmp0(ext, ".json") == 0) return "JSON";
    if (g_strcmp0(ext, ".yaml") == 0 || g_strcmp0(ext, ".yml") == 0) return "YAML";
    if (g_strcmp0(ext, ".xml") == 0) return "XML";
    if (g_strcmp0(ext, ".html") == 0 || g_strcmp0(ext, ".css") == 0) return ext + 1;
    if (g_strcmp0(ext, ".md") == 0) return "Markdown";
    if (g_strcmp0(ext, ".sh") == 0 || g_strcmp0(ext, ".bash") == 0) return "Shell";
    if (g_strcmp0(ext, ".sql") == 0) return "SQL";
    if (g_strcmp0(ext, ".gradle") == 0) return "Gradle";
    return ext + 1;
}

static const char *diff_line_class(const char *line) {
    if (!line) return "diff-line-context";
    if (g_str_has_prefix(line, "diff --git") || g_str_has_prefix(line, "index ") ||
        g_str_has_prefix(line, "new file mode") || g_str_has_prefix(line, "deleted file mode") ||
        g_str_has_prefix(line, "similarity index") || g_str_has_prefix(line, "rename from") ||
        g_str_has_prefix(line, "rename to") || g_str_has_prefix(line, "--- ") || g_str_has_prefix(line, "+++ ")) {
        return "diff-line-meta";
    }
    if (g_str_has_prefix(line, "@@")) return "diff-line-hunk";
    if (line[0] == '+') return "diff-line-added";
    if (line[0] == '-') return "diff-line-deleted";
    if (g_str_has_prefix(line, "Binary files ")) return "diff-line-meta";
    return "diff-line-context";
}

static GtkWidget *diff_patch_line(const char *line) {
    const char *display = line && *line ? line : " ";
    char *valid = NULL;
    if (!g_utf8_validate(display, -1, NULL)) {
        valid = g_utf8_make_valid(display, -1);
        display = valid;
    }
    GtkWidget *label = make_label(display, "diff-line");
    gtk_widget_add_css_class(label, diff_line_class(line));
    gtk_label_set_wrap(GTK_LABEL(label), FALSE);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    g_free(valid);
    return label;
}

static void render_diff_patch(GtkWidget *box, DiffFileView *view) {
    clear_box(box);
    if (!view || !view->app || !view->app->current_project) {
        gtk_box_append(GTK_BOX(box), make_label("No project selected", "status"));
        return;
    }

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(header, "diff-detail-header");
    GtkWidget *language = make_label(diff_language_for_path(view->path), "diff-language");
    gtk_box_append(GTK_BOX(header), language);
    GtkWidget *legend = make_label("+ added  ·  − deleted  ·  @@ hunk", "diff-legend");
    gtk_widget_set_hexpand(legend, TRUE);
    gtk_box_append(GTK_BOX(header), legend);
    gtk_box_append(GTK_BOX(box), header);

    ClarcGitDiffFile file = { .status = view->status, .path = view->path, .old_path = view->old_path };
    GError *error = NULL;
    char *patch = clarc_git_diff_file_patch_read(view->app->current_project->path, view->base, &file, &error);
    if (!patch) {
        gtk_box_append(GTK_BOX(box), make_label(error ? error->message : "Could not load diff", "status"));
        g_clear_error(&error);
        return;
    }
    if (!*patch) {
        gtk_box_append(GTK_BOX(box), make_label("No textual diff for this file", "status"));
        g_free(patch);
        return;
    }

    char **lines = g_strsplit(patch, "\n", -1);
    const int max_lines = 800;
    int shown = 0;
    for (int i = 0; lines[i] && shown < max_lines; i++) {
        gtk_box_append(GTK_BOX(box), diff_patch_line(lines[i]));
        shown++;
    }
    if (lines[shown]) {
        char *more = g_strdup_printf("… diff truncated after %d lines", max_lines);
        gtk_box_append(GTK_BOX(box), make_label(more, "status"));
        g_free(more);
    }
    g_strfreev(lines);
    g_free(patch);
}

static char *load_diff_patch_for_view(DiffFileView *view, GError **error) {
    if (!view || !view->app || !view->app->current_project) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "No project selected");
        return NULL;
    }
    ClarcGitDiffFile file = { .status = view->status, .path = view->path, .old_path = view->old_path };
    char *patch = clarc_git_diff_file_patch_read(view->app->current_project->path, view->base, &file, error);
    if (!patch) return NULL;
    if (!g_utf8_validate(patch, -1, NULL)) {
        char *valid = g_utf8_make_valid(patch, -1);
        g_free(patch);
        patch = valid;
    }
    return patch;
}

static void diff_buffer_create_tags(GtkTextBuffer *buffer) {
    gtk_text_buffer_create_tag(buffer, "diff-meta", "foreground", "#6B6960", "background", "#E8E5DC", NULL);
    gtk_text_buffer_create_tag(buffer, "diff-hunk", "foreground", "#395E78", "background", "#D8E0EA", "weight", PANGO_WEIGHT_BOLD, NULL);
    gtk_text_buffer_create_tag(buffer, "diff-added", "foreground", "#295A2B", "background", "#DDE8D2", NULL);
    gtk_text_buffer_create_tag(buffer, "diff-deleted", "foreground", "#8A3328", "background", "#F1D8D2", NULL);
}

static const char *diff_tag_for_line(const char *line) {
    const char *klass = diff_line_class(line);
    if (g_strcmp0(klass, "diff-line-meta") == 0) return "diff-meta";
    if (g_strcmp0(klass, "diff-line-hunk") == 0) return "diff-hunk";
    if (g_strcmp0(klass, "diff-line-added") == 0) return "diff-added";
    if (g_strcmp0(klass, "diff-line-deleted") == 0) return "diff-deleted";
    return NULL;
}

static void diff_buffer_set_patch(GtkTextBuffer *buffer, const char *patch) {
    gtk_text_buffer_set_text(buffer, "", 0);
    GtkTextIter iter;
    gtk_text_buffer_get_start_iter(buffer, &iter);
    char **lines = g_strsplit(patch ? patch : "", "\n", -1);
    for (int i = 0; lines[i]; i++) {
        GtkTextIter start = iter;
        gtk_text_buffer_insert(buffer, &iter, lines[i], -1);
        if (lines[i + 1]) gtk_text_buffer_insert(buffer, &iter, "\n", 1);
        const char *tag = diff_tag_for_line(lines[i]);
        if (tag) gtk_text_buffer_apply_tag_by_name(buffer, tag, &start, &iter);
    }
    g_strfreev(lines);
}

#ifndef CLARC_WITH_GTKSOURCEVIEW
static GtkWidget *diff_viewer_line_row(const char *line, int number) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(row, "diff-viewer-line-row");
    gtk_widget_add_css_class(row, diff_line_class(line));

    char *num_text = g_strdup_printf("%d", number);
    GtkWidget *num = make_label(num_text, "diff-viewer-line-number");
    gtk_label_set_xalign(GTK_LABEL(num), 1.0f);
    gtk_label_set_wrap(GTK_LABEL(num), FALSE);
    gtk_box_append(GTK_BOX(row), num);
    g_free(num_text);

    const char *display = line && *line ? line : " ";
    char *valid = NULL;
    if (!g_utf8_validate(display, -1, NULL)) {
        valid = g_utf8_make_valid(display, -1);
        display = valid;
    }
    GtkWidget *content = make_label(display, "diff-viewer-line-content");
    gtk_label_set_wrap(GTK_LABEL(content), FALSE);
    gtk_label_set_selectable(GTK_LABEL(content), TRUE);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_box_append(GTK_BOX(row), content);
    g_free(valid);
    return row;
}

static GtkWidget *diff_viewer_rich_plain_widget(const char *patch) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(box, "diff-viewer-plain");
    char **lines = g_strsplit(patch ? patch : "", "\n", -1);
    for (int i = 0; lines[i]; i++) {
        gtk_box_append(GTK_BOX(box), diff_viewer_line_row(lines[i], i + 1));
    }
    g_strfreev(lines);
    return box;
}
#endif

static GtkWidget *diff_viewer_text_widget(DiffFileView *view, const char *patch) {
    GtkWidget *text = NULL;
    GtkTextBuffer *buffer = NULL;
#ifdef CLARC_WITH_GTKSOURCEVIEW
    GtkSourceLanguageManager *manager = gtk_source_language_manager_get_default();
    GtkSourceLanguage *language = gtk_source_language_manager_guess_language(manager, view ? view->path : NULL, NULL);
    if (!language) language = gtk_source_language_manager_get_language(manager, "diff");
    GtkSourceBuffer *source_buffer = language ? gtk_source_buffer_new_with_language(language) : gtk_source_buffer_new(NULL);
    gtk_source_buffer_set_highlight_syntax(source_buffer, TRUE);
    text = gtk_source_view_new_with_buffer(source_buffer);
    gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(text), TRUE);
    gtk_source_view_set_highlight_current_line(GTK_SOURCE_VIEW(text), TRUE);
    gtk_source_view_set_tab_width(GTK_SOURCE_VIEW(text), 4);
    buffer = GTK_TEXT_BUFFER(source_buffer);
#else
    (void)view;
    (void)buffer;
    return diff_viewer_rich_plain_widget(patch);
#endif
    gtk_widget_add_css_class(text, "diff-viewer-text");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(text), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(text), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(text), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_NONE);
    diff_buffer_create_tags(buffer);
    diff_buffer_set_patch(buffer, patch);
    g_object_unref(buffer);
    return text;
}

static void open_diff_viewer(DiffFileView *view) {
    if (!view || !view->app) return;
    GError *error = NULL;
    char *patch = load_diff_patch_for_view(view, &error);
    if (!patch) {
        set_status(view->app, error ? error->message : "Could not open diff viewer", TRUE);
        g_clear_error(&error);
        return;
    }

    GtkWidget *window = gtk_application_window_new(view->app->app);
    gtk_window_set_title(GTK_WINDOW(window), view->path ? view->path : "Diff");
    gtk_window_set_default_size(GTK_WINDOW(window), 1120, 780);
    if (view->app->window) gtk_window_set_transient_for(GTK_WINDOW(window), GTK_WINDOW(view->app->window));

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(root, "diff-viewer");
    gtk_window_set_child(GTK_WINDOW(window), root);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(header, "diff-viewer-header");
    gtk_box_append(GTK_BOX(root), header);

    GtkWidget *badge = make_label(diff_status_label(view->status), "diff-status-badge");
    gtk_widget_add_css_class(badge, diff_status_class(view->status));
    gtk_label_set_xalign(GTK_LABEL(badge), 0.5f);
    gtk_box_append(GTK_BOX(header), badge);

    char *display_path = view->old_path && *view->old_path ? g_strdup_printf("%s → %s", view->old_path, view->path ? view->path : "") : g_strdup(view->path ? view->path : "Diff");
    GtkWidget *title = make_label(display_path, "diff-viewer-title");
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_wrap(GTK_LABEL(title), FALSE);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_box_append(GTK_BOX(header), title);
    g_free(display_path);

    GtkWidget *language = make_label(diff_language_for_path(view->path), "diff-language");
    gtk_box_append(GTK_BOX(header), language);

    GtkWidget *engine = make_label(
#ifdef CLARC_WITH_GTKSOURCEVIEW
        "GtkSourceView"
#else
        "Plain GTK"
#endif
        , "diff-viewer-engine");
    gtk_box_append(GTK_BOX(header), engine);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_add_css_class(scroll, "diff-viewer-scroll");
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    GtkWidget *text = diff_viewer_text_widget(view, patch);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), text);
    gtk_box_append(GTK_BOX(root), scroll);

    g_free(patch);
    gtk_window_present(GTK_WINDOW(window));
}

static void open_diff_viewer_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    open_diff_viewer(user_data);
}

static void diff_file_expanded(GObject *object, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    (void)user_data;
    GtkExpander *expander = GTK_EXPANDER(object);
    if (!gtk_expander_get_expanded(expander)) return;
    DiffFileView *view = g_object_get_data(object, "diff-file-view");
    if (!view || view->loaded) return;
    GtkWidget *child = gtk_expander_get_child(expander);
    if (!child) return;
    render_diff_patch(child, view);
    view->loaded = TRUE;
}

static GtkWidget *diff_stat_card(const char *value, const char *caption) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_add_css_class(box, "diff-stat-card");
    gtk_widget_set_hexpand(box, TRUE);
    GtkWidget *value_label = make_label(value, "diff-stat-value");
    gtk_label_set_xalign(GTK_LABEL(value_label), 0.5f);
    GtkWidget *caption_label = make_label(caption, "diff-stat-caption");
    gtk_label_set_xalign(GTK_LABEL(caption_label), 0.5f);
    gtk_box_append(GTK_BOX(box), value_label);
    gtk_box_append(GTK_BOX(box), caption_label);
    return box;
}

static GtkWidget *diff_file_row(App *app, const ClarcGitDiffSummary *diff, const ClarcGitDiffFile *file) {
    GtkWidget *expander = gtk_expander_new(NULL);
    gtk_widget_add_css_class(expander, "diff-file-expander");

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_widget_add_css_class(row, "diff-file-row");

    GtkWidget *badge = make_label(diff_status_label(file ? file->status : NULL), "diff-status-badge");
    gtk_widget_add_css_class(badge, diff_status_class(file ? file->status : NULL));
    gtk_label_set_xalign(GTK_LABEL(badge), 0.5f);
    gtk_box_append(GTK_BOX(row), badge);

    char *path_text = NULL;
    if (file && file->old_path && *file->old_path) path_text = g_strdup_printf("%s → %s", file->old_path, file->path ? file->path : "");
    else path_text = g_strdup(file && file->path ? file->path : "");
    GtkWidget *path = make_label(path_text, "diff-file-path");
    gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_wrap(GTK_LABEL(path), FALSE);
    gtk_widget_set_hexpand(path, TRUE);
    gtk_box_append(GTK_BOX(row), path);
    g_free(path_text);

    GtkWidget *language = make_label(diff_language_for_path(file ? file->path : NULL), "diff-file-language");
    gtk_label_set_wrap(GTK_LABEL(language), FALSE);
    gtk_box_append(GTK_BOX(row), language);

    GtkWidget *child = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(child, "diff-detail");
    gtk_box_append(GTK_BOX(child), make_label("Loading diff…", "status"));

    DiffFileView *view = g_new0(DiffFileView, 1);
    view->app = app;
    view->base = g_strdup(diff ? diff->base : NULL);
    view->path = g_strdup(file ? file->path : NULL);
    view->old_path = g_strdup(file ? file->old_path : NULL);
    view->status = g_strdup(file ? file->status : NULL);

    GtkWidget *open_button = gtk_button_new_with_label("↗");
    gtk_widget_add_css_class(open_button, "diff-open-button");
    gtk_widget_set_tooltip_text(open_button, "Open rich diff viewer");
    g_signal_connect(open_button, "clicked", G_CALLBACK(open_diff_viewer_clicked), view);
    gtk_box_append(GTK_BOX(row), open_button);

    gtk_expander_set_label_widget(GTK_EXPANDER(expander), row);
    gtk_expander_set_child(GTK_EXPANDER(expander), child);
    g_object_set_data_full(G_OBJECT(expander), "diff-file-view", view, (GDestroyNotify)diff_file_view_free);
    g_signal_connect(expander, "notify::expanded", G_CALLBACK(diff_file_expanded), NULL);
    return expander;
}

static void refresh_diff_panel(App *app) {
    if (!app->diff_box) return;
    clear_box(app->diff_box);
    if (!app->current_project || !g_file_test(app->current_project->path, G_FILE_TEST_IS_DIR)) {
        gtk_box_append(GTK_BOX(app->diff_box), make_label("No project folder", "status"));
        return;
    }

    ClarcGitDiffSummary *diff = clarc_git_diff_summary_read(app->current_project->path);
    if (!diff || !diff->is_repo) {
        gtk_box_append(GTK_BOX(app->diff_box), make_label(diff && diff->error ? diff->error : "Not a git repository", "status"));
        clarc_git_diff_summary_free(diff);
        return;
    }

    if (diff->error) {
        gtk_box_append(GTK_BOX(app->diff_box), make_label(diff->error, "status"));
        clarc_git_diff_summary_free(diff);
        return;
    }

    char *title_text = g_strdup_printf("Diff vs %s", diff->target ? diff->target : "target");
    GtkWidget *title = make_label(title_text, "diff-title");
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_wrap(GTK_LABEL(title), FALSE);
    gtk_box_append(GTK_BOX(app->diff_box), title);
    g_free(title_text);

    GtkWidget *stats = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(stats, "diff-stats");
    char *files = g_strdup_printf("%d", diff->changed_files);
    char *adds = g_strdup_printf("+%d", diff->insertions);
    char *dels = g_strdup_printf("-%d", diff->deletions);
    gtk_box_append(GTK_BOX(stats), diff_stat_card(files, "files"));
    gtk_box_append(GTK_BOX(stats), diff_stat_card(adds, "added"));
    gtk_box_append(GTK_BOX(stats), diff_stat_card(dels, "deleted"));
    gtk_box_append(GTK_BOX(app->diff_box), stats);
    g_free(files);
    g_free(adds);
    g_free(dels);

    if (!diff->files || diff->files->len == 0) {
        gtk_box_append(GTK_BOX(app->diff_box), make_label("No branch diff against merge target", "status"));
        clarc_git_diff_summary_free(diff);
        return;
    }

    const guint limit = 120;
    guint shown = MIN(diff->files->len, limit);
    for (guint i = 0; i < shown; i++) {
        gtk_box_append(GTK_BOX(app->diff_box), diff_file_row(app, diff, g_ptr_array_index(diff->files, i)));
    }
    if (diff->files->len > shown) {
        char *more = g_strdup_printf("… %u more files", diff->files->len - shown);
        gtk_box_append(GTK_BOX(app->diff_box), make_label(more, "status"));
        g_free(more);
    }
    clarc_git_diff_summary_free(diff);
}

static void refresh_project_tools(App *app) {
    if (!app->current_project) return;
    refresh_diff_panel(app);
    ClarcGitStatus git = clarc_git_status_read(app->current_project->path);
    char *summary = clarc_git_status_summary(&git);
    gtk_label_set_text(GTK_LABEL(app->git_status_label), summary);
    g_free(summary);
    clarc_git_status_clear(&git);
    refresh_worktrees(app);
}

static void refresh_clicked(GtkButton *button, gpointer user_data) { (void)button; refresh_project_tools(user_data); }

static void github_token_response(GtkDialog *dialog, int response, gpointer user_data) {
    App *app = user_data;
    if (response == GTK_RESPONSE_ACCEPT) {
        GtkWidget *entry = g_object_get_data(G_OBJECT(dialog), "token-entry");
        const char *token = gtk_editable_get_text(GTK_EDITABLE(entry));
        GError *error = NULL;
        if (!clarc_secret_store_github_token(token, &error)) {
            set_status(app, error ? error->message : "Could not store GitHub token", TRUE);
            g_clear_error(&error);
        } else {
            set_status(app, "GitHub token stored", FALSE);
        }
        refresh_project_tools(app);
    } else if (response == 2) {
        clarc_secret_delete_github_token(NULL);
        refresh_project_tools(app);
    }
    gtk_window_destroy(GTK_WINDOW(dialog));
}

static void github_clicked(GtkButton *button, gpointer user_data) {
    (void)button; App *app = user_data;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("GitHub Token", GTK_WINDOW(app->window), GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Delete", 2, "Save", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(box, 14); gtk_widget_set_margin_bottom(box, 14); gtk_widget_set_margin_start(box, 14); gtk_widget_set_margin_end(box, 14);
    GtkWidget *label = gtk_label_new("Paste a GitHub token. It is stored through libsecret when available, with a private XDG fallback for headless systems.");
    gtk_label_set_wrap(GTK_LABEL(label), TRUE); gtk_label_set_xalign(GTK_LABEL(label), 0);
    GtkWidget *entry = gtk_entry_new(); gtk_entry_set_visibility(GTK_ENTRY(entry), FALSE); gtk_widget_add_css_class(entry, "clarc-entry");
    g_object_set_data(G_OBJECT(dialog), "token-entry", entry);
    gtk_box_append(GTK_BOX(box), label); gtk_box_append(GTK_BOX(box), entry); gtk_box_append(GTK_BOX(area), box);
    g_signal_connect(dialog, "response", G_CALLBACK(github_token_response), app);
    gtk_window_present(GTK_WINDOW(dialog));
}


static void copy_conversation_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    App *app = user_data;
    char *text = clarc_session_copy_text(app ? app->current_session : NULL);
    if (!text || !*text) {
        set_status(app, "No conversation to copy", FALSE);
        g_free(text);
        return;
    }
    GdkDisplay *display = gtk_widget_get_display(app->window);
    GdkClipboard *clipboard = display ? gdk_display_get_clipboard(display) : NULL;
    if (clipboard) {
        gdk_clipboard_set_text(clipboard, text);
        set_status(app, "Conversation copied", FALSE);
    } else {
        set_status(app, "Clipboard unavailable", TRUE);
    }
    g_free(text);
}

static void terminal_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    App *app = user_data;
    if (!app || !app->content_split) return;
    if (app->terminal_pane) {
        app->terminal_pane = NULL;
        gtk_paned_set_end_child(GTK_PANED(app->content_split), NULL);
        set_status(app, "Terminal closed", FALSE);
        return;
    }
    app->terminal_pane = clarc_terminal_panel_new(app->current_project ? app->current_project->path : g_get_home_dir(), G_CALLBACK(terminal_clicked), app);
    gtk_paned_set_end_child(GTK_PANED(app->content_split), app->terminal_pane);
    gtk_paned_set_position(GTK_PANED(app->content_split), MAX(360, gtk_widget_get_height(app->content_split) / 2));
    set_status(app, "Terminal opened", FALSE);
}

static void completion_hide(App *app) {
    if (!app || !app->completion_popover) return;
    gtk_popover_popdown(GTK_POPOVER(app->completion_popover));
    g_clear_pointer(&app->completion_first_replacement, g_free);
    app->completion_first_start = 0;
    app->completion_first_end = 0;
    app->completion_selected_index = 0;
    app->completion_count = 0;
}

static gboolean completion_is_trigger_key(guint keyval) {
    return keyval == GDK_KEY_slash || keyval == GDK_KEY_at;
}

static gboolean completion_is_delete_key(guint keyval) {
    return keyval == GDK_KEY_BackSpace || keyval == GDK_KEY_Delete || keyval == GDK_KEY_KP_Delete;
}

static char *quote_completion_token(const char *prefix, const char *value, gboolean append_space) {
    gboolean needs_quote = FALSE;
    for (const char *p = value ? value : ""; *p; p++) {
        if (g_ascii_isspace(*p) || *p == '"' || *p == '\'' || *p == '(' || *p == ')') {
            needs_quote = TRUE;
            break;
        }
    }
    char *escaped = NULL;
    char *out = NULL;
    if (needs_quote) {
        escaped = g_strescape(value ? value : "", NULL);
        out = g_strdup_printf("%s\"%s\"%s", prefix, escaped, append_space ? " " : "");
    } else {
        out = g_strdup_printf("%s%s%s", prefix, value ? value : "", append_space ? " " : "");
    }
    g_free(escaped);
    return out;
}

static void completion_replace_token(App *app, const char *replacement, int start_offset, int end_offset, gboolean hide_after) {
    if (!app || !replacement || !app->input) return;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->input));
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_offset(buffer, &start, start_offset);
    gtk_text_buffer_get_iter_at_offset(buffer, &end, end_offset);
    app->suppress_completion = TRUE;
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_buffer_get_iter_at_offset(buffer, &start, start_offset);
    gtk_text_buffer_insert(buffer, &start, replacement, -1);
    int cursor_offset = start_offset + (int)g_utf8_strlen(replacement, -1);
    gtk_text_buffer_get_iter_at_offset(buffer, &start, cursor_offset);
    gtk_text_buffer_place_cursor(buffer, &start);
    gtk_text_buffer_end_user_action(buffer);
    app->suppress_completion = FALSE;
    if (hide_after) completion_hide(app);
    gtk_widget_grab_focus(app->input);
}

static void completion_apply(App *app, const char *replacement, int start_offset, int end_offset) {
    completion_replace_token(app, replacement, start_offset, end_offset, TRUE);
}

static void completion_clicked(GtkButton *button, gpointer user_data) {
    (void)user_data;
    CompletionAction *action = g_object_get_data(G_OBJECT(button), "completion-action");
    if (!action) return;
    completion_apply(action->app, action->replacement, action->start_offset, action->end_offset);
}

static GtkWidget *completion_button_at(App *app, int index) {
    if (!app || !app->completion_box || index < 0) return NULL;
    GtkWidget *child = gtk_widget_get_first_child(app->completion_box);
    for (int i = 0; child && i < index; i++) child = gtk_widget_get_next_sibling(child);
    return child;
}

static void completion_update_selection(App *app, int new_index) {
    if (!app || app->completion_count == 0) return;
    if (new_index < 0) new_index = (int)app->completion_count - 1;
    if (new_index >= (int)app->completion_count) new_index = 0;
    app->completion_selected_index = new_index;

    GtkWidget *child = gtk_widget_get_first_child(app->completion_box);
    for (int i = 0; child; i++, child = gtk_widget_get_next_sibling(child)) {
        if (i == app->completion_selected_index) gtk_widget_add_css_class(child, "completion-row-selected");
        else gtk_widget_remove_css_class(child, "completion-row-selected");
    }
}

static gboolean completion_apply_selected(App *app) {
    if (!app || app->completion_count == 0) return FALSE;
    GtkWidget *button = completion_button_at(app, app->completion_selected_index);
    CompletionAction *action = button ? g_object_get_data(G_OBJECT(button), "completion-action") : NULL;
    if (!action) {
        if (!app->completion_first_replacement) return FALSE;
        completion_apply(app, app->completion_first_replacement, app->completion_first_start, app->completion_first_end);
        return TRUE;
    }
    completion_apply(action->app, action->replacement, action->start_offset, action->end_offset);
    return TRUE;
}

static void completion_add_candidate_full(App *app, const char *display, const char *detail, const char *replacement, int start_offset, int end_offset, gboolean is_at, gboolean is_dir, const char *value, guint *count) {
    if (!app || !app->completion_box || !display || !replacement || !count || *count >= 12) return;
    CompletionAction *action = g_new0(CompletionAction, 1);
    action->app = app;
    action->replacement = g_strdup(replacement);
    action->value = g_strdup(value);
    action->start_offset = start_offset;
    action->end_offset = end_offset;
    action->is_at = is_at;
    action->is_dir = is_dir;

    GtkWidget *button = gtk_button_new();
    gtk_widget_set_focusable(button, FALSE);
    gtk_widget_add_css_class(button, "completion-row");
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    GtkWidget *title = make_label(display, "completion-title");
    gtk_box_append(GTK_BOX(row), title);
    if (detail && *detail) {
        GtkWidget *subtitle = make_label(detail, "completion-detail");
        gtk_box_append(GTK_BOX(row), subtitle);
    }
    gtk_button_set_child(GTK_BUTTON(button), row);
    g_object_set_data_full(G_OBJECT(button), "completion-action", action, (GDestroyNotify)completion_action_free);
    g_object_set_data(G_OBJECT(button), "completion-index", GUINT_TO_POINTER(*count));
    g_signal_connect(button, "clicked", G_CALLBACK(completion_clicked), NULL);
    gtk_box_append(GTK_BOX(app->completion_box), button);

    if (*count == 0) {
        app->completion_first_replacement = g_strdup(replacement);
        app->completion_first_start = start_offset;
        app->completion_first_end = end_offset;
    }
    (*count)++;
}

static void completion_add_candidate(App *app, const char *display, const char *detail, const char *replacement, int start_offset, int end_offset, guint *count) {
    completion_add_candidate_full(app, display, detail, replacement, start_offset, end_offset, FALSE, FALSE, NULL, count);
}

static void completion_add_status_row(App *app, const char *title_text, const char *detail_text) {
    if (!app || !app->completion_box) return;
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(row, "completion-row");
    GtkWidget *title = make_label(title_text ? title_text : "", "completion-title");
    gtk_box_append(GTK_BOX(row), title);
    if (detail_text && *detail_text) {
        GtkWidget *detail = make_label(detail_text, "completion-detail");
        gtk_box_append(GTK_BOX(row), detail);
    }
    gtk_box_append(GTK_BOX(app->completion_box), row);
}

static void completion_show_at_input_left(App *app) {
    if (!app || !app->completion_popover || !app->input) return;
    double ax = 0;
    double ay = 0;
    if (app->completion_anchor && gtk_widget_get_root(app->input) && gtk_widget_get_root(app->completion_anchor)) {
        graphene_point_t point = GRAPHENE_POINT_INIT(0, 0);
        graphene_point_t translated = GRAPHENE_POINT_INIT(0, 0);
        if (gtk_widget_compute_point(app->input, app->completion_anchor, &point, &translated)) {
            ax = translated.x;
            ay = translated.y;
        }
    }
    GdkRectangle pointing = { (int)ax, (int)ay, 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(app->completion_popover), &pointing);
    gtk_popover_popup(GTK_POPOVER(app->completion_popover));
    gtk_widget_grab_focus(app->input);
}

static gboolean name_matches_prefix(const char *name, const char *prefix) {
    return !prefix || !*prefix || g_str_has_prefix(name ? name : "", prefix);
}

static void completion_add_slash_file_dir(App *app, GHashTable *seen, const char *base, const char *prefix, const char *source, int start_offset, int end_offset, guint *count) {
    if (!base || !g_file_test(base, G_FILE_TEST_IS_DIR)) return;
    GDir *dir = g_dir_open(base, 0, NULL);
    if (!dir) return;
    const char *name = NULL;
    while ((name = g_dir_read_name(dir)) && *count < 12) {
        if (!name_matches_prefix(name, prefix)) continue;
        char *path = g_build_filename(base, name, NULL);
        gboolean regular = g_file_test(path, G_FILE_TEST_IS_REGULAR);
        g_free(path);
        if (!regular) continue;
        char *stem = g_strdup(name);
        char *dot = strrchr(stem, '.');
        if (!dot || !(g_strcmp0(dot, ".md") == 0 || g_strcmp0(dot, ".txt") == 0 || g_strcmp0(dot, ".toml") == 0)) {
            g_free(stem);
            continue;
        }
        *dot = '\0';
        if (!name_matches_prefix(stem, prefix) || g_hash_table_contains(seen, stem)) {
            g_free(stem);
            continue;
        }
        g_hash_table_add(seen, g_strdup(stem));
        char *display = g_strdup_printf("/%s", stem);
        char *replacement = g_strdup_printf("/%s ", stem);
        completion_add_candidate(app, display, source, replacement, start_offset, end_offset, count);
        g_free(replacement);
        g_free(display);
        g_free(stem);
    }
    g_dir_close(dir);
}

static void completion_add_slash_skills(App *app, GHashTable *seen, const char *base, const char *prefix, const char *source, int start_offset, int end_offset, guint *count) {
    if (!base || !g_file_test(base, G_FILE_TEST_IS_DIR)) return;
    GDir *dir = g_dir_open(base, 0, NULL);
    if (!dir) return;
    const char *name = NULL;
    while ((name = g_dir_read_name(dir)) && *count < 12) {
        if (!name_matches_prefix(name, prefix) || g_hash_table_contains(seen, name)) continue;
        char *skill = g_build_filename(base, name, "SKILL.md", NULL);
        gboolean exists = g_file_test(skill, G_FILE_TEST_IS_REGULAR);
        g_free(skill);
        if (!exists) continue;
        g_hash_table_add(seen, g_strdup(name));
        char *display = g_strdup_printf("/%s", name);
        char *replacement = g_strdup_printf("/%s ", name);
        completion_add_candidate(app, display, source, replacement, start_offset, end_offset, count);
        g_free(replacement);
        g_free(display);
    }
    g_dir_close(dir);
}

static void completion_populate_slash(App *app, const char *prefix, int start_offset, int end_offset, guint *count) {
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    const char *cwd = app->current_project ? app->current_project->path : NULL;
    const char *home = g_get_home_dir();
    char *project_claude = cwd ? g_build_filename(cwd, ".claude", "commands", NULL) : NULL;
    char *home_claude = home ? g_build_filename(home, ".claude", "commands", NULL) : NULL;
    char *project_claude_skills = cwd ? g_build_filename(cwd, ".claude", "skills", NULL) : NULL;
    char *home_claude_skills = home ? g_build_filename(home, ".claude", "skills", NULL) : NULL;
    char *project_skills = cwd ? g_build_filename(cwd, ".codex", "skills", NULL) : NULL;
    char *home_skills = home ? g_build_filename(home, ".codex", "skills", NULL) : NULL;
    char *project_agents = cwd ? g_build_filename(cwd, ".codex", "agents", NULL) : NULL;
    char *home_agents = home ? g_build_filename(home, ".codex", "agents", NULL) : NULL;

    completion_add_slash_file_dir(app, seen, project_claude, prefix, "project .claude command", start_offset, end_offset, count);
    completion_add_slash_skills(app, seen, project_claude_skills, prefix, "project Claude skill", start_offset, end_offset, count);
    completion_add_slash_skills(app, seen, project_skills, prefix, "project skill", start_offset, end_offset, count);
    completion_add_slash_file_dir(app, seen, project_agents, prefix, "project agent", start_offset, end_offset, count);
    completion_add_slash_file_dir(app, seen, home_claude, prefix, "home .claude command", start_offset, end_offset, count);
    completion_add_slash_skills(app, seen, home_claude_skills, prefix, "home Claude skill", start_offset, end_offset, count);
    completion_add_slash_skills(app, seen, home_skills, prefix, "installed skill", start_offset, end_offset, count);
    completion_add_slash_file_dir(app, seen, home_agents, prefix, "installed agent", start_offset, end_offset, count);

    g_free(project_claude); g_free(home_claude); g_free(project_claude_skills); g_free(home_claude_skills); g_free(project_skills); g_free(home_skills); g_free(project_agents); g_free(home_agents);
    g_hash_table_unref(seen);
}

static gboolean completion_file_search_should_skip(const char *name, gboolean is_dir) {
    if (!name || !*name) return TRUE;
    if (name[0] == '.') return TRUE;
    if (!is_dir) return FALSE;
    return g_strcmp0(name, ".git") == 0 ||
           g_strcmp0(name, ".build") == 0 ||
           g_strcmp0(name, ".swiftpm") == 0 ||
           g_strcmp0(name, "DerivedData") == 0 ||
           g_strcmp0(name, "node_modules") == 0 ||
           g_strcmp0(name, "Pods") == 0 ||
           g_strcmp0(name, "build") == 0;
}

static int completion_file_match_score(const char *relative_path, const char *query_folded) {
    if (!relative_path) return -1;
    if (!query_folded || !*query_folded) return 40;

    char *path_folded = g_utf8_casefold(relative_path, -1);
    char *basename = g_path_get_basename(relative_path);
    char *basename_folded = g_utf8_casefold(basename, -1);

    int score = -1;
    if (g_str_has_prefix(basename_folded, query_folded)) {
        score = 0;
    } else if (strstr(basename_folded, query_folded)) {
        score = 10;
    } else if (g_str_has_prefix(path_folded, query_folded)) {
        score = 20;
    } else if (strstr(path_folded, query_folded)) {
        score = 30;
    }

    g_free(basename_folded);
    g_free(basename);
    g_free(path_folded);
    return score;
}

static int completion_file_candidate_compare(gconstpointer a, gconstpointer b) {
    const CompletionFileCandidate *left = *(CompletionFileCandidate * const *)a;
    const CompletionFileCandidate *right = *(CompletionFileCandidate * const *)b;
    if (left->score != right->score) return left->score - right->score;
    return g_utf8_collate(left->relative_path, right->relative_path);
}

static void completion_collect_matching_files(
    const char *dir_path,
    const char *base_path,
    const char *query_folded,
    GPtrArray *matches,
    guint depth,
    guint *visited
) {
    if (!dir_path || !base_path || !matches || !visited || depth > 8 || *visited > 5000) return;

    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) return;

    const char *name = NULL;
    while ((name = g_dir_read_name(dir)) && *visited <= 5000) {
        char *entry_path = g_build_filename(dir_path, name, NULL);
        gboolean is_dir = g_file_test(entry_path, G_FILE_TEST_IS_DIR);
        gboolean is_file = g_file_test(entry_path, G_FILE_TEST_IS_REGULAR);
        if (completion_file_search_should_skip(name, is_dir)) {
            g_free(entry_path);
            continue;
        }

        if (is_dir) {
            completion_collect_matching_files(entry_path, base_path, query_folded, matches, depth + 1, visited);
            g_free(entry_path);
            continue;
        }

        if (!is_file) {
            g_free(entry_path);
            continue;
        }

        (*visited)++;
        const char *relative = entry_path + strlen(base_path);
        if (*relative == G_DIR_SEPARATOR) relative++;
        int score = completion_file_match_score(relative, query_folded);
        if (score >= 0) {
            CompletionFileCandidate *candidate = g_new0(CompletionFileCandidate, 1);
            candidate->relative_path = g_strdup(relative);
            candidate->score = score;
            g_ptr_array_add(matches, candidate);
        }
        g_free(entry_path);
    }

    g_dir_close(dir);
}

static GPtrArray *completion_search_files_sync(const char *cwd, const char *prefix) {
    if (!cwd) return g_ptr_array_new_with_free_func((GDestroyNotify)completion_file_candidate_free);
    char *query_folded = g_utf8_casefold(prefix ? prefix : "", -1);
    GPtrArray *matches = g_ptr_array_new_with_free_func((GDestroyNotify)completion_file_candidate_free);
    guint visited = 0;
    completion_collect_matching_files(cwd, cwd, query_folded, matches, 0, &visited);
    g_ptr_array_sort(matches, completion_file_candidate_compare);
    g_free(query_folded);
    return matches;
}

static void completion_populate_at_results(App *app, GPtrArray *matches, int start_offset, int end_offset, guint *count) {
    if (!matches) return;
    for (guint i = 0; i < matches->len && *count < 12; i++) {
        CompletionFileCandidate *candidate = g_ptr_array_index(matches, i);
        const char *relative_path = candidate->relative_path;
        char *display = g_path_get_basename(relative_path);
        char *detail = g_path_get_dirname(relative_path);
        if (g_strcmp0(detail, ".") == 0) {
            g_free(detail);
            detail = g_strdup("project root");
        }
        char *replacement = quote_completion_token("@", relative_path, TRUE);
        completion_add_candidate_full(app, display, detail, replacement, start_offset, end_offset, TRUE, FALSE, relative_path, count);
        g_free(replacement);
        g_free(detail);
        g_free(display);
    }
}

static void completion_at_search_worker(GTask *task, gpointer source_object, gpointer task_data, GCancellable *cancellable) {
    (void)source_object; (void)cancellable;
    CompletionSearchRequest *request = task_data;
    GPtrArray *matches = completion_search_files_sync(request->cwd, request->prefix);
    g_task_return_pointer(task, matches, (GDestroyNotify)g_ptr_array_unref);
}

static void completion_at_search_done(GObject *source_object, GAsyncResult *result, gpointer user_data) {
    (void)source_object; (void)user_data;
    GTask *task = G_TASK(result);
    CompletionSearchRequest *request = g_task_get_task_data(task);
    App *app = request ? request->app : NULL;
    GPtrArray *matches = g_task_propagate_pointer(task, NULL);
    if (!app || !matches) {
        if (matches) g_ptr_array_unref(matches);
        return;
    }

    gboolean is_slash = FALSE;
    char *current_prefix = NULL;
    int start_offset = 0;
    int end_offset = 0;
    gboolean token_matches =
        request->generation == app->completion_search_generation &&
        completion_token_from_cursor(app, &is_slash, &current_prefix, &start_offset, &end_offset) &&
        !is_slash &&
        start_offset == request->start_offset &&
        end_offset == request->end_offset &&
        g_strcmp0(current_prefix, request->prefix) == 0;
    g_free(current_prefix);

    if (!token_matches) {
        g_ptr_array_unref(matches);
        return;
    }

    clear_box(app->completion_box);
    g_clear_pointer(&app->completion_first_replacement, g_free);
    app->completion_count = 0;
    app->completion_selected_index = 0;

    guint count = 0;
    completion_populate_at_results(app, matches, request->start_offset, request->end_offset, &count);
    g_ptr_array_unref(matches);

    if (count == 0) {
        completion_add_status_row(app, "No matching files", "Keep typing to refine the @ query");
    } else {
        app->completion_count = count;
        completion_update_selection(app, 0);
    }
    completion_show_at_input_left(app);
}

static void completion_start_at_search(App *app, const char *prefix, int start_offset, int end_offset) {
    const char *cwd = app->current_project ? app->current_project->path : NULL;
    if (!cwd) {
        completion_add_status_row(app, "No project selected", "");
        completion_show_at_input_left(app);
        return;
    }

    app->completion_search_generation++;
    clear_box(app->completion_box);
    g_clear_pointer(&app->completion_first_replacement, g_free);
    app->completion_count = 0;
    app->completion_selected_index = 0;
    completion_add_status_row(app, "Searching files…", "Results will update as you keep typing");
    completion_show_at_input_left(app);

    CompletionSearchRequest *request = g_new0(CompletionSearchRequest, 1);
    request->app = app;
    request->cwd = g_strdup(cwd);
    request->prefix = g_strdup(prefix ? prefix : "");
    request->start_offset = start_offset;
    request->end_offset = end_offset;
    request->generation = app->completion_search_generation;

    GTask *task = g_task_new(NULL, NULL, completion_at_search_done, NULL);
    g_task_set_task_data(task, request, (GDestroyNotify)completion_search_request_free);
    g_task_run_in_thread(task, completion_at_search_worker);
    g_object_unref(task);
}

static gboolean completion_token_from_cursor(App *app, gboolean *is_slash, char **prefix_out, int *start_offset, int *end_offset) {
    if (!app || !app->input) return FALSE;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->input));
    GtkTextIter cursor, line_start;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    line_start = cursor;
    gtk_text_iter_set_line_offset(&line_start, 0);
    char *before = gtk_text_buffer_get_text(buffer, &line_start, &cursor, FALSE);
    int line_start_offset = gtk_text_iter_get_offset(&line_start);
    int cursor_offset = gtk_text_iter_get_offset(&cursor);

    char *line = before;
    while (*line && g_ascii_isspace(*line)) line++;
    if (*line == '/' && !g_ascii_isspace(line[1]) && line[1] != '/') {
        const char *token = line + 1;
        if (!strchr(token, ' ') && !strchr(token, '\t')) {
            *is_slash = TRUE;
            *prefix_out = g_strdup(token);
            *start_offset = line_start_offset + (int)g_utf8_strlen(before, line - before);
            *end_offset = cursor_offset;
            g_free(before);
            return TRUE;
        }
    }

    const char *at = NULL;
    for (const char *p = before; *p; p = g_utf8_next_char(p)) {
        if (g_ascii_isspace(*p)) at = NULL;
        else if (*p == '@' && (p == before || !(g_ascii_isalnum((guchar)p[-1]) || p[-1] == '_'))) at = p;
    }
    if (at) {
        *is_slash = FALSE;
        *prefix_out = g_strdup(at + 1);
        *start_offset = line_start_offset + (int)g_utf8_strlen(before, at - before);
        *end_offset = cursor_offset;
        g_free(before);
        return TRUE;
    }
    g_free(before);
    return FALSE;
}

static void completion_update(App *app) {
    if (!app || !app->completion_popover || app->suppress_completion) return;
    if (app->completion_suppressed_after_delete) {
        completion_hide(app);
        return;
    }
    clear_box(app->completion_box);
    g_clear_pointer(&app->completion_first_replacement, g_free);
    app->completion_count = 0;
    app->completion_selected_index = 0;

    gboolean is_slash = FALSE;
    char *prefix = NULL;
    int start_offset = 0;
    int end_offset = 0;
    if (!completion_token_from_cursor(app, &is_slash, &prefix, &start_offset, &end_offset)) {
        completion_hide(app);
        return;
    }

    guint count = 0;
    if (!is_slash) {
        completion_start_at_search(app, prefix, start_offset, end_offset);
        g_free(prefix);
        return;
    }

    completion_populate_slash(app, prefix, start_offset, end_offset, &count);
    g_free(prefix);

    if (count == 0) {
        completion_hide(app);
        return;
    }
    app->completion_count = count;
    completion_update_selection(app, 0);
    completion_show_at_input_left(app);
}

static void input_buffer_changed(GtkTextBuffer *buffer, gpointer user_data) {
    (void)buffer;
    completion_update(user_data);
}

static void input_cursor_notify(GObject *object, GParamSpec *pspec, gpointer user_data) {
    (void)object; (void)pspec;
    completion_update(user_data);
}

static char *input_text(App *app) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->input));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static void clear_input(App *app) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->input));
    gtk_text_buffer_set_text(buffer, "", -1);
    app->completion_suppressed_after_delete = FALSE;
    completion_hide(app);
}

static void send_prompt(App *app) {
    char *text = input_text(app);
    char *trimmed = g_strdup(text ? text : "");
    g_free(text);
    g_strstrip(trimmed);
    if (!*trimmed) { g_free(trimmed); return; }
    if (!app->current_project) { g_free(trimmed); return; }
    if (!app->current_session) app->current_session = clarc_session_new(app->current_project->id, combo_text(app->model_combo), combo_text(app->effort_combo), combo_text(app->permission_combo));
    gboolean should_add_session_row = !session_is_listed(app, app->current_session);
    ClarcMessage *user = clarc_message_new("user", trimmed, FALSE);
    clarc_session_add_message(app->current_session, user);
    if (should_add_session_row) {
        if (!app->sessions) app->sessions = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_session_free);
        g_ptr_array_add(app->sessions, app->current_session);
        append_session_row(app, app->current_session);
        update_sidebar_selection(app);
    }
    append_message_view(app, user);
    clear_input(app);
    app->streaming_message = NULL;
    gtk_widget_set_sensitive(app->send_button, FALSE);
    set_status(app, "Starting Claude…", FALSE);
    const char *sid = app->current_session->claude_session_id;
    if (app->permission) clarc_permission_server_set_project_key(app->permission, app->current_project->path);
    const char *permission_mode = combo_text(app->permission_combo);
    char *settings_path = NULL;
    if (app->permission && g_strcmp0(permission_mode, "bypassPermissions") != 0) {
        clarc_permission_server_refresh_run_token(app->permission);
        GError *settings_error = NULL;
        settings_path = clarc_permission_server_write_settings_file(app->permission, &settings_error);
        if (!settings_path && settings_error) {
            set_status(app, settings_error->message, TRUE);
            g_clear_error(&settings_error);
        }
    }
    char *expanded_prompt = clarc_prompt_context_expand(trimmed, app->current_project->path);
    clarc_claude_send(app->claude, expanded_prompt, app->current_project->path, sid, combo_text(app->model_combo), combo_text(app->effort_combo), permission_mode, settings_path, on_text, on_tool, on_status_cb, on_done, app);
    g_free(expanded_prompt);
    g_free(settings_path);
    g_free(trimmed);
}

static void send_clicked(GtkButton *button, gpointer user_data) { (void)button; send_prompt(user_data); }

static gboolean input_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data) {
    (void)controller; (void)keycode;
    App *app = user_data;
    if (completion_is_delete_key(keyval)) {
        app->completion_suppressed_after_delete = FALSE;
        return FALSE;
    }
    if (completion_is_trigger_key(keyval)) app->completion_suppressed_after_delete = FALSE;
    if (app->completion_popover && gtk_widget_get_visible(app->completion_popover)) {
        if (keyval == GDK_KEY_Escape) {
            completion_hide(app);
            return TRUE;
        }
        if (keyval == GDK_KEY_Down) {
            completion_update_selection(app, app->completion_selected_index + 1);
            return TRUE;
        }
        if (keyval == GDK_KEY_Up) {
            completion_update_selection(app, app->completion_selected_index - 1);
            return TRUE;
        }
        if ((keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab ||
             keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) &&
            completion_apply_selected(app)) {
            return TRUE;
        }
    }
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && !(state & GDK_SHIFT_MASK)) {
        send_prompt(user_data);
        return TRUE;
    }
    return FALSE;
}

static void new_chat_clicked(GtkButton *button, gpointer user_data) {
    (void)button; App *app = user_data;
    if (!app->current_project) return;
    ClarcSession *session = clarc_session_new(app->current_project->id, combo_text(app->model_combo), combo_text(app->effort_combo), combo_text(app->permission_combo));
    if (!app->sessions) app->sessions = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_session_free);
    g_ptr_array_add(app->sessions, session);
    append_session_row(app, session);
    app->current_session = session;
    update_sidebar_selection(app);
    clarc_persistence_save_session(app->persistence, session, NULL);
    refresh_chat(app);
    gtk_label_set_text(GTK_LABEL(app->title_label), session->title ? session->title : "New Session");
    set_status(app, "New chat created", FALSE);
}

static void add_project_response(GtkNativeDialog *dialog, int response, gpointer user_data) {
    App *app = user_data;
    if (response == GTK_RESPONSE_ACCEPT) {
        GFile *file = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog));
        char *path = g_file_get_path(file);
        char *name = g_path_get_basename(path);
        ClarcProject *project = clarc_project_new(name, path);
        g_ptr_array_add(app->projects, project);
        clarc_persistence_save_projects(app->persistence, app->projects, NULL);
        refresh_projects(app);
        select_project(app, project);
        g_free(name); g_free(path); g_object_unref(file);
    }
    g_object_unref(dialog);
}

static void add_project_clicked(GtkButton *button, gpointer user_data) {
    App *app = user_data; (void)button;
    GtkFileChooserNative *dialog = gtk_file_chooser_native_new("Add Project Folder", GTK_WINDOW(app->window), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Add", "Cancel");
    g_signal_connect(dialog, "response", G_CALLBACK(add_project_response), app);
    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

static GtkWidget *make_dropdown(const char * const *items, guint selected) {
    GtkStringList *list = gtk_string_list_new(items);
    GtkWidget *dd = gtk_drop_down_new(G_LIST_MODEL(list), NULL);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), selected);
    return dd;
}

static void activate(GtkApplication *gtk_app, gpointer user_data) {
    App *app = user_data; app->app = gtk_app;
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, clarc_theme_css());
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);

    app->window = gtk_application_window_new(gtk_app);
    app->permission = clarc_permission_server_new(GTK_WINDOW(app->window));
    gtk_window_set_title(GTK_WINDOW(app->window), "Clarc Linux");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 820);
    GtkWidget *root = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(root, "root");
    gtk_paned_set_wide_handle(GTK_PANED(root), FALSE);
    gtk_paned_set_resize_start_child(GTK_PANED(root), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(root), FALSE);
    gtk_paned_set_resize_end_child(GTK_PANED(root), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(root), FALSE);
    gtk_window_set_child(GTK_WINDOW(app->window), root);

    GtkWidget *sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(sidebar, 320, -1);
    gtk_widget_set_margin_top(sidebar, 14);
    gtk_widget_set_margin_bottom(sidebar, 14);
    gtk_widget_set_margin_start(sidebar, 14);
    gtk_widget_set_margin_end(sidebar, 14);
    gtk_widget_add_css_class(sidebar, "sidebar");
    gtk_paned_set_start_child(GTK_PANED(root), sidebar);

    GtkWidget *sidebar_split = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_add_css_class(sidebar_split, "sidebar-split");
    gtk_widget_set_vexpand(sidebar_split, TRUE);
    gtk_paned_set_wide_handle(GTK_PANED(sidebar_split), FALSE);
    gtk_paned_set_resize_start_child(GTK_PANED(sidebar_split), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(sidebar_split), FALSE);
    gtk_paned_set_resize_end_child(GTK_PANED(sidebar_split), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(sidebar_split), FALSE);
    gtk_box_append(GTK_BOX(sidebar), sidebar_split);

    GtkWidget *sidebar_top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(sidebar_top, "sidebar-section");
    gtk_widget_set_vexpand(sidebar_top, TRUE);
    gtk_paned_set_start_child(GTK_PANED(sidebar_split), sidebar_top);

    GtkWidget *brand = make_label("Clarc", "section-title"); gtk_box_append(GTK_BOX(sidebar_top), brand);
    GtkWidget *add_project = make_center_button("Add Project", "secondary-button"); g_signal_connect(add_project, "clicked", G_CALLBACK(add_project_clicked), app); gtk_box_append(GTK_BOX(sidebar_top), add_project);
    GtkWidget *projects_title = make_label("PROJECTS", "section-title"); gtk_box_append(GTK_BOX(sidebar_top), projects_title);
    app->project_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4); gtk_box_append(GTK_BOX(sidebar_top), app->project_list);
    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL); gtk_box_append(GTK_BOX(sidebar_top), sep);
    GtkWidget *sessions_title = make_label("SESSIONS", "section-title"); gtk_box_append(GTK_BOX(sidebar_top), sessions_title);
    GtkWidget *new_chat = make_center_button("New Chat", "secondary-button"); g_signal_connect(new_chat, "clicked", G_CALLBACK(new_chat_clicked), app); gtk_box_append(GTK_BOX(sidebar_top), new_chat);
    GtkWidget *session_scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(session_scroll, TRUE); app->session_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(session_scroll), app->session_list); gtk_box_append(GTK_BOX(sidebar_top), session_scroll);

    GtkWidget *sidebar_bottom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(sidebar_bottom, "sidebar-section");
    gtk_widget_set_vexpand(sidebar_bottom, TRUE);
    gtk_paned_set_end_child(GTK_PANED(sidebar_split), sidebar_bottom);
    gtk_paned_set_position(GTK_PANED(sidebar_split), 390);

    GtkWidget *project_tools_title = make_label("PROJECT TOOLS", "section-title"); gtk_box_append(GTK_BOX(sidebar_bottom), project_tools_title);
    GtkWidget *tool_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4); gtk_box_append(GTK_BOX(sidebar_bottom), tool_buttons);
    GtkWidget *refresh_button = make_center_button("Refresh", "secondary-button"); g_signal_connect(refresh_button, "clicked", G_CALLBACK(refresh_clicked), app); gtk_box_append(GTK_BOX(tool_buttons), refresh_button);
    GtkWidget *github_button = make_center_button("GitHub", "secondary-button"); g_signal_connect(github_button, "clicked", G_CALLBACK(github_clicked), app); gtk_box_append(GTK_BOX(tool_buttons), github_button);
    GtkWidget *terminal_button = make_center_button("Terminal", "secondary-button"); g_signal_connect(terminal_button, "clicked", G_CALLBACK(terminal_clicked), app); gtk_box_append(GTK_BOX(tool_buttons), terminal_button);
    app->git_status_label = make_label("Git status", "status"); gtk_box_append(GTK_BOX(sidebar_bottom), app->git_status_label);
    app->worktree_button = make_left_button("Worktree", "secondary-button");
    gtk_widget_add_css_class(app->worktree_button, "worktree-trigger");
    gtk_widget_set_visible(app->worktree_button, FALSE);
    g_signal_connect(app->worktree_button, "clicked", G_CALLBACK(worktree_menu_clicked), app);
    gtk_box_append(GTK_BOX(sidebar_bottom), app->worktree_button);
    app->worktree_popover = gtk_popover_new();
    gtk_widget_add_css_class(app->worktree_popover, "worktree-popover");
    gtk_popover_set_has_arrow(GTK_POPOVER(app->worktree_popover), FALSE);
    gtk_popover_set_position(GTK_POPOVER(app->worktree_popover), GTK_POS_RIGHT);
    app->worktree_popover_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(app->worktree_popover_box, "worktree-list");
    gtk_popover_set_child(GTK_POPOVER(app->worktree_popover), app->worktree_popover_box);
    gtk_widget_set_parent(app->worktree_popover, app->worktree_button);
    GtkWidget *diff_scroll = gtk_scrolled_window_new(); gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(diff_scroll), 120); gtk_widget_set_vexpand(diff_scroll, TRUE);
    gtk_widget_add_css_class(diff_scroll, "diff-scroll");
    app->diff_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(app->diff_box, "diff-panel");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(diff_scroll), app->diff_box); gtk_box_append(GTK_BOX(sidebar_bottom), diff_scroll);

    GtkWidget *main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0); gtk_widget_add_css_class(main, "main-pane"); gtk_widget_set_hexpand(main, TRUE); gtk_paned_set_end_child(GTK_PANED(root), main); gtk_paned_set_position(GTK_PANED(root), 340);
    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10); gtk_widget_add_css_class(toolbar, "toolbar"); gtk_widget_set_margin_top(toolbar, 8); gtk_widget_set_margin_bottom(toolbar, 8); gtk_widget_set_margin_start(toolbar, 12); gtk_widget_set_margin_end(toolbar, 12); gtk_box_append(GTK_BOX(main), toolbar);
    app->title_label = make_label("Clarc Linux", "title");
    gtk_label_set_ellipsize(GTK_LABEL(app->title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_wrap(GTK_LABEL(app->title_label), FALSE);
    gtk_widget_set_hexpand(app->title_label, TRUE);
    gtk_box_append(GTK_BOX(toolbar), app->title_label);
    GtkWidget *copy_button = make_center_button("Copy Conversation", "secondary-button");
    g_signal_connect(copy_button, "clicked", G_CALLBACK(copy_conversation_clicked), app);
    gtk_box_append(GTK_BOX(toolbar), copy_button);
    const char *models[] = { "", "sonnet", "opus", "haiku", NULL }; app->model_combo = make_dropdown(models, 2); gtk_box_append(GTK_BOX(toolbar), app->model_combo);
    const char *efforts[] = { "auto", "low", "medium", "high", "xhigh", NULL }; app->effort_combo = make_dropdown(efforts, 4); gtk_box_append(GTK_BOX(toolbar), app->effort_combo);
    const char *perms[] = { "default", "acceptEdits", "plan", "bypassPermissions", NULL }; app->permission_combo = make_dropdown(perms, 3); gtk_box_append(GTK_BOX(toolbar), app->permission_combo);

    app->content_split = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_add_css_class(app->content_split, "content-split");
    gtk_widget_set_vexpand(app->content_split, TRUE);
    gtk_widget_set_overflow(app->content_split, GTK_OVERFLOW_VISIBLE);
    gtk_paned_set_wide_handle(GTK_PANED(app->content_split), FALSE);
    gtk_paned_set_resize_start_child(GTK_PANED(app->content_split), TRUE);
    gtk_paned_set_resize_end_child(GTK_PANED(app->content_split), TRUE);
    gtk_box_append(GTK_BOX(main), app->content_split);

    GtkWidget *conversation = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_overflow(conversation, GTK_OVERFLOW_VISIBLE);
    gtk_widget_set_vexpand(conversation, TRUE);
    gtk_widget_set_hexpand(conversation, TRUE);
    gtk_paned_set_start_child(GTK_PANED(app->content_split), conversation);

    app->prompt_split = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_add_css_class(app->prompt_split, "prompt-split");
    gtk_widget_set_vexpand(app->prompt_split, TRUE);
    gtk_widget_set_hexpand(app->prompt_split, TRUE);
    gtk_widget_set_overflow(app->prompt_split, GTK_OVERFLOW_VISIBLE);
    gtk_paned_set_wide_handle(GTK_PANED(app->prompt_split), FALSE);
    gtk_paned_set_resize_start_child(GTK_PANED(app->prompt_split), TRUE);
    gtk_paned_set_shrink_start_child(GTK_PANED(app->prompt_split), FALSE);
    gtk_paned_set_resize_end_child(GTK_PANED(app->prompt_split), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(app->prompt_split), FALSE);
    gtk_box_append(GTK_BOX(conversation), app->prompt_split);

    app->chat_scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(app->chat_scroll, TRUE); gtk_widget_set_hexpand(app->chat_scroll, TRUE); gtk_widget_add_css_class(app->chat_scroll, "chat"); app->chat_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6); gtk_widget_add_css_class(app->chat_box, "chat-area"); gtk_widget_set_margin_top(app->chat_box, 12); gtk_widget_set_margin_bottom(app->chat_box, 12); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(app->chat_scroll), app->chat_box); gtk_paned_set_start_child(GTK_PANED(app->prompt_split), app->chat_scroll);

    GtkWidget *prompt_area = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(prompt_area, "prompt-pane");
    gtk_widget_set_vexpand(prompt_area, TRUE);
    gtk_widget_set_hexpand(prompt_area, TRUE);
    gtk_widget_set_overflow(prompt_area, GTK_OVERFLOW_VISIBLE);
    gtk_paned_set_end_child(GTK_PANED(app->prompt_split), prompt_area);
    gtk_paned_set_position(GTK_PANED(app->prompt_split), 720);

    GtkWidget *status_strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(status_strip, "status-strip");
    app->status_label = make_label("Idle", "status-strip-state");
    gtk_widget_set_size_request(app->status_label, 130, -1);
    gtk_label_set_ellipsize(GTK_LABEL(app->status_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_wrap(GTK_LABEL(app->status_label), FALSE);
    gtk_box_append(GTK_BOX(status_strip), app->status_label);
    GtkWidget *dot = gtk_label_new("•");
    gtk_widget_add_css_class(dot, "status-strip-dot");
    gtk_box_append(GTK_BOX(status_strip), dot);
    app->path_label = make_label("Native GTK port", "status-strip-path");
    gtk_label_set_ellipsize(GTK_LABEL(app->path_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_wrap(GTK_LABEL(app->path_label), FALSE);
    gtk_widget_set_hexpand(app->path_label, TRUE);
    gtk_box_append(GTK_BOX(status_strip), app->path_label);
    gtk_box_append(GTK_BOX(prompt_area), status_strip);

    GtkWidget *inputbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10); gtk_widget_add_css_class(inputbar, "inputbar"); gtk_widget_set_vexpand(inputbar, TRUE); gtk_widget_set_overflow(inputbar, GTK_OVERFLOW_VISIBLE); gtk_box_append(GTK_BOX(prompt_area), inputbar);
    app->completion_anchor = gtk_overlay_new();
    gtk_widget_set_hexpand(app->completion_anchor, TRUE);
    gtk_widget_set_vexpand(app->completion_anchor, TRUE);
    gtk_widget_set_overflow(app->completion_anchor, GTK_OVERFLOW_VISIBLE);
    GtkWidget *input_scroll = gtk_scrolled_window_new();
    gtk_widget_set_hexpand(input_scroll, TRUE);
    gtk_widget_set_vexpand(input_scroll, TRUE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(input_scroll), 46);
    gtk_widget_add_css_class(input_scroll, "clarc-entry");
    app->input = gtk_text_view_new();
    gtk_widget_add_css_class(app->input, "clarc-input");
    gtk_widget_set_vexpand(app->input, TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app->input), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(app->input), FALSE);
    gtk_widget_set_tooltip_text(app->input, "Message Claude Code…  Enter sends, Shift+Enter inserts a newline.");
    app->completion_popover = gtk_popover_new();
    gtk_widget_add_css_class(app->completion_popover, "completion-popover");
    gtk_widget_set_focusable(app->completion_popover, FALSE);
    gtk_popover_set_has_arrow(GTK_POPOVER(app->completion_popover), FALSE);
    gtk_popover_set_autohide(GTK_POPOVER(app->completion_popover), FALSE);
    gtk_popover_set_position(GTK_POPOVER(app->completion_popover), GTK_POS_TOP);
    app->completion_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(app->completion_box, "completion-list");
    app->completion_scroll = gtk_scrolled_window_new();
    gtk_widget_set_focusable(app->completion_scroll, FALSE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app->completion_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(app->completion_scroll), 340);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(app->completion_scroll), 260);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(app->completion_scroll), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(app->completion_scroll), app->completion_box);
    gtk_popover_set_child(GTK_POPOVER(app->completion_popover), app->completion_scroll);
    GtkTextBuffer *input_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->input));
    g_signal_connect(input_buffer, "changed", G_CALLBACK(input_buffer_changed), app);
    g_signal_connect(input_buffer, "notify::cursor-position", G_CALLBACK(input_cursor_notify), app);
    GtkEventController *input_keys = gtk_event_controller_key_new();
    /* Capture arrow keys before GtkTextView consumes Left/Right for cursor movement. */
    gtk_event_controller_set_propagation_phase(input_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(input_keys, "key-pressed", G_CALLBACK(input_key_pressed), app);
    gtk_widget_add_controller(app->input, input_keys);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(input_scroll), app->input);
    gtk_overlay_set_child(GTK_OVERLAY(app->completion_anchor), input_scroll);
    gtk_widget_set_parent(app->completion_popover, app->completion_anchor);
    gtk_box_append(GTK_BOX(inputbar), app->completion_anchor);
    app->send_button = gtk_button_new_with_label("Send"); gtk_widget_add_css_class(app->send_button, "accent-button"); gtk_widget_set_valign(app->send_button, GTK_ALIGN_CENTER); g_signal_connect(app->send_button, "clicked", G_CALLBACK(send_clicked), app); gtk_box_append(GTK_BOX(inputbar), app->send_button);

    refresh_projects(app);
    if (app->projects->len > 0) select_project(app, g_ptr_array_index(app->projects, 0));
    else {
        char *cwd = g_get_current_dir(); ClarcProject *project = clarc_project_new("Current Folder", cwd); g_ptr_array_add(app->projects, project); clarc_persistence_save_projects(app->persistence, app->projects, NULL); refresh_projects(app); select_project(app, project); g_free(cwd);
    }
    GError *permission_error = NULL;
    gboolean permission_ok = clarc_permission_server_start(app->permission, &permission_error);
    char *version = clarc_claude_check_version();
    if (permission_ok) {
        char *status = g_strdup_printf("%s · hooks :%u", version, clarc_permission_server_port(app->permission));
        set_status(app, status, g_str_has_prefix(version, "Claude CLI not"));
        g_free(status);
    } else {
        set_status(app, permission_error ? permission_error->message : "Permission server failed", TRUE);
        g_clear_error(&permission_error);
    }
    g_free(version);
    gtk_window_present(GTK_WINDOW(app->window));
}


static int run_self_test(void) {
    char *tmp = g_dir_make_tmp("clarc-linux-test-XXXXXX", NULL);
    if (!tmp) { g_printerr("failed to create temp dir\n"); return 1; }
    g_setenv("XDG_DATA_HOME", tmp, TRUE);
    ClarcPersistence *p = clarc_persistence_new();
    GPtrArray *projects = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_project_free);
    ClarcProject *project = clarc_project_new("Fixture", tmp);
    char *project_id = g_strdup(project->id);
    g_ptr_array_add(projects, project);
    if (!clarc_persistence_save_projects(p, projects, NULL)) { g_printerr("save projects failed\n"); return 1; }
    GPtrArray *loaded_projects = clarc_persistence_load_projects(p);
    if (loaded_projects->len != 1) { g_printerr("project load count mismatch\n"); return 1; }
    ClarcSession *session = clarc_session_new(project_id, "sonnet", "auto", "default");
    clarc_session_add_message(session, clarc_message_new("user", "hello", FALSE));
    clarc_session_add_message(session, clarc_message_new("assistant", "world", FALSE));
    if (!clarc_persistence_save_session(p, session, NULL)) { g_printerr("save session failed\n"); return 1; }
    GPtrArray *sessions = clarc_persistence_load_sessions(p, project_id);
    if (sessions->len != 1) { g_printerr("session load count mismatch\n"); return 1; }
    ClarcSession *loaded = g_ptr_array_index(sessions, 0);
    if (loaded->messages->len != 2) { g_printerr("message load count mismatch\n"); return 1; }
    if (!clarc_permission_bash_is_safe_read_only("git status && rg Clarc")) { g_printerr("safe bash rejected\n"); return 1; }
    if (clarc_permission_bash_is_safe_read_only("git reset --hard")) { g_printerr("mutating git accepted\n"); return 1; }
    if (clarc_permission_bash_is_safe_read_only("cat README.md > out.txt")) { g_printerr("write redirect accepted\n"); return 1; }
    ClarcPermissionServer *perm = clarc_permission_server_new(NULL);
    if (!clarc_permission_server_start(perm, NULL)) { g_printerr("permission server start failed\n"); return 1; }
    char *settings = clarc_permission_server_generate_settings(perm);
    if (!settings || !strstr(settings, "PreToolUse") || !strstr(settings, "127.0.0.1")) { g_printerr("settings generation failed\n"); return 1; }
    g_free(settings);
    clarc_permission_server_free(perm);
    g_print("self-test ok\n");
    g_ptr_array_unref(sessions);
    clarc_session_free(session);
    g_ptr_array_unref(loaded_projects);
    g_ptr_array_unref(projects);
    g_free(project_id);
    clarc_persistence_free(p);
    char *quoted_tmp = g_shell_quote(tmp);
    char *rm_cmd = g_strdup_printf("rm -rf -- %s", quoted_tmp);
    g_spawn_command_line_sync(rm_cmd, NULL, NULL, NULL, NULL);
    g_free(rm_cmd);
    g_free(quoted_tmp);
    g_free(tmp);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && g_strcmp0(argv[1], "--version") == 0) { g_print("Clarc Linux native port 0.1.0\n"); return 0; }
    if (argc > 1 && g_strcmp0(argv[1], "--self-test") == 0) return run_self_test();
    clarc_terminal_prepare_environment();
    g_log_set_writer_func(clarc_log_writer, NULL, NULL);
    App app = {0};
    app.persistence = clarc_persistence_new();
    app.claude = clarc_claude_service_new();
    app.projects = clarc_persistence_load_projects(app.persistence);
    GtkApplication *gtk_app = gtk_application_new("com.idealapp.ClarcLinux", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(gtk_app, "activate", G_CALLBACK(activate), &app);
    int status = g_application_run(G_APPLICATION(gtk_app), argc, argv);
    g_object_unref(gtk_app);
    if (app.projects) g_ptr_array_unref(app.projects);
    if (app.sessions) g_ptr_array_unref(app.sessions);
    g_free(app.completion_first_replacement);
    clarc_permission_server_free(app.permission);
    clarc_claude_service_free(app.claude);
    clarc_persistence_free(app.persistence);
    return status;
}
