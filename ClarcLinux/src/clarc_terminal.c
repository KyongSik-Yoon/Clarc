#include "clarc_terminal.h"
#include <glib.h>
#include <pty.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <string.h>
#include <stdint.h>

typedef enum {
    TERM_FILTER_TEXT,
    TERM_FILTER_ESC,
    TERM_FILTER_CSI,
    TERM_FILTER_OSC,
    TERM_FILTER_OSC_ESC,
    TERM_FILTER_ST_STRING,
    TERM_FILTER_ST_ESC
} TerminalFilterState;

typedef struct {
    int fd;
    GPid pid;
    GtkTextBuffer *buffer;
    GtkWidget *view;
    GtkWidget *entry;
    char *cwd;
    GMutex mutex;
    gboolean closed;
    gint refs;
    TerminalFilterState filter_state;
} TerminalSession;

static TerminalSession *terminal_session_ref(TerminalSession *s) {
    g_atomic_int_inc(&s->refs);
    return s;
}

static void terminal_session_unref(TerminalSession *s) {
    if (!s || !g_atomic_int_dec_and_test(&s->refs)) return;
    if (s->buffer) g_object_unref(s->buffer);
    g_free(s->cwd);
    g_mutex_clear(&s->mutex);
    g_free(s);
}

char *clarc_terminal_default_shell(void) {
    const char *shell = g_getenv("SHELL");
    return g_strdup(shell && *shell ? shell : "/bin/sh");
}

char **clarc_terminal_external_argv_for(const char *program, const char *cwd) {
    if (!program || !*program) return NULL;
    char *base = g_path_get_basename(program);
    const char *dir = cwd && *cwd ? cwd : g_get_home_dir();
    char **argv = NULL;

    if (g_strcmp0(base, "ghostty") == 0) {
        char *working_directory = g_strdup_printf("--working-directory=%s", dir);
        argv = g_new0(char *, 3);
        argv[0] = g_strdup(program);
        argv[1] = working_directory;
    } else if (g_strcmp0(base, "kitty") == 0) {
        argv = g_new0(char *, 4);
        argv[0] = g_strdup(program);
        argv[1] = g_strdup("--directory");
        argv[2] = g_strdup(dir);
    } else if (g_strcmp0(base, "alacritty") == 0) {
        argv = g_new0(char *, 4);
        argv[0] = g_strdup(program);
        argv[1] = g_strdup("--working-directory");
        argv[2] = g_strdup(dir);
    } else if (g_strcmp0(base, "wezterm") == 0) {
        argv = g_new0(char *, 5);
        argv[0] = g_strdup(program);
        argv[1] = g_strdup("start");
        argv[2] = g_strdup("--cwd");
        argv[3] = g_strdup(dir);
    } else if (g_strcmp0(base, "gnome-terminal") == 0) {
        char *working_directory = g_strdup_printf("--working-directory=%s", dir);
        argv = g_new0(char *, 3);
        argv[0] = g_strdup(program);
        argv[1] = working_directory;
    } else if (g_strcmp0(base, "konsole") == 0) {
        argv = g_new0(char *, 4);
        argv[0] = g_strdup(program);
        argv[1] = g_strdup("--workdir");
        argv[2] = g_strdup(dir);
    } else if (g_strcmp0(base, "xfce4-terminal") == 0) {
        char *working_directory = g_strdup_printf("--working-directory=%s", dir);
        argv = g_new0(char *, 3);
        argv[0] = g_strdup(program);
        argv[1] = working_directory;
    } else if (g_strcmp0(base, "xterm") == 0) {
        argv = g_new0(char *, 8);
        argv[0] = g_strdup(program);
        argv[1] = g_strdup("-e");
        argv[2] = g_strdup("sh");
        argv[3] = g_strdup("-lc");
        argv[4] = g_strdup("cd \"$1\" && exec \"${SHELL:-/bin/sh}\" -i");
        argv[5] = g_strdup("clarc-terminal");
        argv[6] = g_strdup(dir);
    } else {
        argv = g_new0(char *, 2);
        argv[0] = g_strdup(program);
    }

    g_free(base);
    return argv;
}

static gboolean terminal_program_is_available(const char *program) {
    if (!program || !*program) return FALSE;
    if (strchr(program, G_DIR_SEPARATOR)) return g_file_test(program, G_FILE_TEST_IS_EXECUTABLE);
    char *found = g_find_program_in_path(program);
    gboolean ok = found != NULL;
    g_free(found);
    return ok;
}

static gboolean terminal_spawn_argv(char **argv, const char *cwd) {
    if (!argv || !argv[0]) return FALSE;
    GError *error = NULL;
    gboolean ok = g_spawn_async(cwd && *cwd ? cwd : NULL,
                                argv,
                                NULL,
                                G_SPAWN_SEARCH_PATH,
                                NULL,
                                NULL,
                                NULL,
                                &error);
    if (!ok && error) g_clear_error(&error);
    return ok;
}

static gboolean terminal_try_external(const char *cwd) {
    const char *preferred = g_getenv("CLARC_TERMINAL");
    if (preferred && g_ascii_strcasecmp(preferred, "embedded") == 0) return FALSE;

    const char *fallbacks[] = {
        "ghostty",
        "kitty",
        "alacritty",
        "wezterm",
        "gnome-terminal",
        "konsole",
        "xfce4-terminal",
        "xterm",
        NULL
    };

    if (preferred && *preferred) {
        char **argv = clarc_terminal_external_argv_for(preferred, cwd);
        gboolean ok = terminal_program_is_available(preferred) && terminal_spawn_argv(argv, cwd);
        g_strfreev(argv);
        if (ok) return TRUE;
    }

    for (int i = 0; fallbacks[i]; i++) {
        if (!terminal_program_is_available(fallbacks[i])) continue;
        char **argv = clarc_terminal_external_argv_for(fallbacks[i], cwd);
        gboolean ok = terminal_spawn_argv(argv, cwd);
        g_strfreev(argv);
        if (ok) return TRUE;
    }
    return FALSE;
}

static void append_printable_terminal_byte(GString *out, unsigned char c) {
    if (c == '\n' || c == '\t') {
        g_string_append_c(out, (char)c);
    } else if (c == '\r') {
        /* PTYs normally emit CRLF. Keeping only LF avoids double-spaced output. */
        return;
    } else if (c == '\b' || c == 0x7f) {
        if (out->len > 0) g_string_truncate(out, out->len - 1);
    } else if (c >= 0x20 || c >= 0x80) {
        g_string_append_c(out, (char)c);
    }
}

static char *terminal_filter_output(const char *input, gssize len, TerminalFilterState *state) {
    if (!input) return g_strdup("");
    if (len < 0) len = (gssize)strlen(input);
    TerminalFilterState local_state = state ? *state : TERM_FILTER_TEXT;
    GString *out = g_string_new(NULL);

    for (gssize i = 0; i < len; i++) {
        unsigned char c = (unsigned char)input[i];
        switch (local_state) {
        case TERM_FILTER_TEXT:
            if (c == 0x1b) local_state = TERM_FILTER_ESC;
            else append_printable_terminal_byte(out, c);
            break;
        case TERM_FILTER_ESC:
            if (c == '[') local_state = TERM_FILTER_CSI;
            else if (c == ']') local_state = TERM_FILTER_OSC;
            else if (c == 'P' || c == '_' || c == '^' || c == 'X') local_state = TERM_FILTER_ST_STRING;
            else local_state = TERM_FILTER_TEXT;
            break;
        case TERM_FILTER_CSI:
            if (c >= 0x40 && c <= 0x7e) local_state = TERM_FILTER_TEXT;
            break;
        case TERM_FILTER_OSC:
            if (c == 0x07) local_state = TERM_FILTER_TEXT;
            else if (c == 0x1b) local_state = TERM_FILTER_OSC_ESC;
            break;
        case TERM_FILTER_OSC_ESC:
            local_state = (c == '\\') ? TERM_FILTER_TEXT : TERM_FILTER_OSC;
            break;
        case TERM_FILTER_ST_STRING:
            if (c == 0x1b) local_state = TERM_FILTER_ST_ESC;
            break;
        case TERM_FILTER_ST_ESC:
            local_state = (c == '\\') ? TERM_FILTER_TEXT : TERM_FILTER_ST_STRING;
            break;
        }
    }

    if (state) *state = local_state;
    char *valid = g_utf8_make_valid(out->str, (gssize)out->len);
    g_string_free(out, TRUE);
    return valid;
}

char *clarc_terminal_sanitize_output(const char *input, gssize len) {
    TerminalFilterState state = TERM_FILTER_TEXT;
    return terminal_filter_output(input, len, &state);
}

#ifdef CLARC_WITH_GHOSTTY
#include "ghostty.h"

#define CLARC_GHOSTTY_PLATFORM_LINUX ((ghostty_platform_e)3)

typedef struct {
    ghostty_surface_t surface;
} GhosttyClipboardContext;

typedef struct {
    GtkWidget *panel;
    GtkWidget *gl_area;
    GtkWidget *path_label;
    ghostty_surface_t surface;
    GhosttyClipboardContext *clipboard;
    GtkIMContext *im_context;
    char *cwd;
} GhosttyTerminal;

static ghostty_app_t ghostty_app_singleton = NULL;
static GHashTable *ghostty_surface_map = NULL;
static guint ghostty_tick_source = 0;

#ifdef CLARC_GHOSTTY_HAS_DISPLAY_REALIZED
extern void ghostty_surface_display_realized(ghostty_surface_t surface);
extern void ghostty_surface_display_unrealized(ghostty_surface_t surface);
#endif

static void ghostty_tick_once(void) {
    if (ghostty_app_singleton) ghostty_app_tick(ghostty_app_singleton);
}

static gboolean ghostty_tick_cb(gpointer user_data) {
    (void)user_data;
    ghostty_tick_once();
    return G_SOURCE_CONTINUE;
}

static gboolean ghostty_queue_render_idle(gpointer user_data) {
    GtkWidget *gl = user_data;
    if (GTK_IS_GL_AREA(gl)) gtk_gl_area_queue_render(GTK_GL_AREA(gl));
    g_object_unref(gl);
    return G_SOURCE_REMOVE;
}

typedef struct {
    GtkWidget *label;
    char *text;
} GhosttyLabelUpdate;

static gboolean ghostty_label_update_idle(gpointer user_data) {
    GhosttyLabelUpdate *update = user_data;
    if (GTK_IS_LABEL(update->label)) gtk_label_set_text(GTK_LABEL(update->label), update->text ? update->text : "");
    if (update->label) g_object_unref(update->label);
    g_free(update->text);
    g_free(update);
    return G_SOURCE_REMOVE;
}

static void ghostty_set_label_async(GtkWidget *label, const char *text) {
    if (!GTK_IS_LABEL(label)) return;
    GhosttyLabelUpdate *update = g_new0(GhosttyLabelUpdate, 1);
    update->label = g_object_ref(label);
    update->text = g_strdup(text ? text : "");
    g_main_context_invoke(NULL, ghostty_label_update_idle, update);
}

static gboolean ghostty_tick_remove_cb(gpointer user_data) {
    (void)user_data;
    ghostty_tick_once();
    return G_SOURCE_REMOVE;
}

static void ghostty_wakeup_cb(void *userdata) {
    (void)userdata;
    g_main_context_invoke(NULL, ghostty_tick_remove_cb, NULL);
}

static bool ghostty_action_cb(ghostty_app_t app, ghostty_target_s target, ghostty_action_s action) {
    (void)app;
    if (target.tag != GHOSTTY_TARGET_SURFACE) return FALSE;
    ghostty_surface_t surface = target.target.surface;
    GhosttyTerminal *term = ghostty_surface_map ? g_hash_table_lookup(ghostty_surface_map, surface) : NULL;
    if (!term) return FALSE;

    switch (action.tag) {
    case GHOSTTY_ACTION_RENDER:
        if (term->gl_area) {
            g_main_context_invoke(NULL, ghostty_queue_render_idle, g_object_ref(term->gl_area));
        }
        return TRUE;
    case GHOSTTY_ACTION_PWD:
        if (term->path_label && action.action.pwd.pwd) ghostty_set_label_async(term->path_label, action.action.pwd.pwd);
        return TRUE;
    case GHOSTTY_ACTION_SET_TITLE:
    case GHOSTTY_ACTION_DESKTOP_NOTIFICATION:
    case GHOSTTY_ACTION_RING_BELL:
    case GHOSTTY_ACTION_SHOW_CHILD_EXITED:
        return TRUE;
    default:
        return FALSE;
    }
}

static GhosttyClipboardContext *ghostty_clipboard_context(void *userdata) {
    return userdata ? (GhosttyClipboardContext *)userdata : NULL;
}

static ghostty_surface_t ghostty_clipboard_surface(void *userdata) {
    GhosttyClipboardContext *ctx = ghostty_clipboard_context(userdata);
    return ctx ? ctx->surface : NULL;
}

static GdkClipboard *ghostty_clipboard_for_type(ghostty_clipboard_e type) {
    GdkDisplay *display = gdk_display_get_default();
    if (!display) return NULL;
    return type == GHOSTTY_CLIPBOARD_SELECTION ? gdk_display_get_primary_clipboard(display) : gdk_display_get_clipboard(display);
}

#ifdef CLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT
static bool ghostty_clipboard_has_text_cb(void *userdata, ghostty_clipboard_e clipboard_type) {
    (void)userdata;
    GdkClipboard *clipboard = ghostty_clipboard_for_type(clipboard_type);
    return clipboard && gdk_content_formats_contain_gtype(gdk_clipboard_get_formats(clipboard), G_TYPE_STRING);
}
#endif

typedef struct {
    ghostty_surface_t surface;
    void *state;
} GhosttyPasteRequest;

static void ghostty_paste_read_done(GObject *source, GAsyncResult *result, gpointer user_data) {
    GhosttyPasteRequest *request = user_data;
    GError *error = NULL;
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, &error);
    if (error) g_clear_error(&error);
    if (!text) text = g_strdup("");
    ghostty_surface_complete_clipboard_request(request->surface, text, request->state, TRUE);
    g_free(text);
    g_free(request);
}

#ifdef CLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT
static void ghostty_read_clipboard_cb(void *userdata, ghostty_clipboard_e clipboard_type, void *state) {
#else
static bool ghostty_read_clipboard_cb(void *userdata, ghostty_clipboard_e clipboard_type, void *state) {
#endif
    ghostty_surface_t surface = ghostty_clipboard_surface(userdata);
    GdkClipboard *clipboard = ghostty_clipboard_for_type(clipboard_type);
#ifdef CLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT
    if (!surface || !clipboard) return;
#else
    if (!surface || !clipboard) return false;
#endif
    GhosttyPasteRequest *request = g_new0(GhosttyPasteRequest, 1);
    request->surface = surface;
    request->state = state;
    gdk_clipboard_read_text_async(clipboard, NULL, ghostty_paste_read_done, request);
#ifndef CLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT
    return true;
#endif
}

static void ghostty_confirm_read_clipboard_cb(void *userdata, const char *text, void *state, ghostty_clipboard_request_e request_type) {
    (void)request_type;
    ghostty_surface_t surface = ghostty_clipboard_surface(userdata);
    if (surface) ghostty_surface_complete_clipboard_request(surface, text ? text : "", state, TRUE);
}

static void ghostty_write_clipboard_cb(void *userdata, ghostty_clipboard_e clipboard_type, const ghostty_clipboard_content_s *contents, size_t count, bool confirm) {
    (void)userdata; (void)confirm;
    if (!contents || count == 0 || !contents[0].data) return;
    GdkClipboard *clipboard = ghostty_clipboard_for_type(clipboard_type);
    if (clipboard) gdk_clipboard_set_text(clipboard, contents[0].data);
}

static void ghostty_close_surface_cb(void *userdata, bool process_alive) {
    (void)userdata; (void)process_alive;
}


static void ghostty_append_env(const char *key, const char *value) {
    const char *existing = g_getenv(key);
    if (existing && *existing) {
        if (strstr(existing, value)) return;
        char *combined = g_strdup_printf("%s,%s", existing, value);
        g_setenv(key, combined, TRUE);
        g_free(combined);
    } else {
        g_setenv(key, value, TRUE);
    }
}

static gboolean ghostty_has_terminfo_near(const char *resources_dir) {
    if (!resources_dir || !*resources_dir) return FALSE;
    char *parent = g_path_get_dirname(resources_dir);
    char *ghostty = g_build_filename(parent, "terminfo", "g", "ghostty", NULL);
    char *xterm = g_build_filename(parent, "terminfo", "x", "xterm-ghostty", NULL);
    gboolean ok = g_file_test(ghostty, G_FILE_TEST_IS_REGULAR) || g_file_test(xterm, G_FILE_TEST_IS_REGULAR);
    g_free(xterm);
    g_free(ghostty);
    g_free(parent);
    return ok;
}

static gboolean ghostty_resources_dir_is_valid(const char *path) {
    if (!path || !g_file_test(path, G_FILE_TEST_IS_DIR)) return FALSE;
    char *themes = g_build_filename(path, "themes", NULL);
    char *shell = g_build_filename(path, "shell-integration", NULL);
    gboolean ok = g_file_test(themes, G_FILE_TEST_IS_DIR) &&
                  g_file_test(shell, G_FILE_TEST_IS_DIR) &&
                  ghostty_has_terminfo_near(path);
    g_free(shell);
    g_free(themes);
    return ok;
}

static void ghostty_set_resources_env(void) {
    if (g_getenv("GHOSTTY_RESOURCES_DIR")) return;
    const char *candidates[] = {
#ifdef CLARC_GHOSTTY_ROOT
        CLARC_GHOSTTY_ROOT "/zig-out/share/ghostty",
#endif
        "/usr/local/share/ghostty",
        "/usr/share/ghostty",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        if (ghostty_resources_dir_is_valid(candidates[i])) {
            g_setenv("GHOSTTY_RESOURCES_DIR", candidates[i], TRUE);
            return;
        }
    }
}


static const char *ghostty_embedded_theme_config(void) {
    return
        "# Generated by ClarcLinux for the embedded Ghostty surface only.\n"
        "# This file is loaded through ghostty_config_load_file() and does not\n"
        "# modify ~/.config/ghostty/config or external Ghostty windows.\n"
        "background = f1efe6\n"
        "foreground = 3f3b2f\n"
        "cursor-color = d9785d\n"
        "selection-foreground = 3f3b2f\n"
        "selection-background = e6d5c8\n"
        "palette = 0=#3f3b2f\n"
        "palette = 1=#9b3a2f\n"
        "palette = 2=#6f7f45\n"
        "palette = 3=#b77945\n"
        "palette = 4=#667990\n"
        "palette = 5=#8b6686\n"
        "palette = 6=#5d8178\n"
        "palette = 7=#d9d3c5\n"
        "palette = 8=#726d62\n"
        "palette = 9=#d9785d\n"
        "palette = 10=#8a9b61\n"
        "palette = 11=#d59a63\n"
        "palette = 12=#8798ad\n"
        "palette = 13=#a985a5\n"
        "palette = 14=#7fa69b\n"
        "palette = 15=#f7f4eb\n"
        "search-foreground = 3f3b2f\n"
        "search-background = e0b49f\n"
        "background-opacity = 1\n";
}

static char *ghostty_embedded_theme_path(void) {
    char *dir = g_build_filename(g_get_user_cache_dir(), "Clarc", NULL);
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_free(dir);
        return NULL;
    }
    char *path = g_build_filename(dir, "embedded-ghostty-theme.conf", NULL);
    g_free(dir);
    GError *error = NULL;
    if (!g_file_set_contents(path, ghostty_embedded_theme_config(), -1, &error)) {
        if (error) g_clear_error(&error);
        g_free(path);
        return NULL;
    }
    return path;
}

static void ghostty_load_embedded_theme(ghostty_config_t config) {
    char *path = ghostty_embedded_theme_path();
    if (!path) return;
    ghostty_config_load_file(config, path);
    g_free(path);
}

static gboolean ghostty_init_runtime(void) {
    if (ghostty_app_singleton) return TRUE;
    if (ghostty_init(0, NULL) != GHOSTTY_SUCCESS) return FALSE;

    ghostty_config_t config = ghostty_config_new();
    ghostty_config_load_default_files(config);
    ghostty_config_load_recursive_files(config);
    ghostty_load_embedded_theme(config);
    ghostty_config_finalize(config);

    ghostty_runtime_config_s runtime = {0};
    runtime.supports_selection_clipboard = TRUE;
    runtime.wakeup_cb = ghostty_wakeup_cb;
    runtime.action_cb = ghostty_action_cb;
#ifdef CLARC_GHOSTTY_HAS_CLIPBOARD_HAS_TEXT
    runtime.clipboard_has_text_cb = ghostty_clipboard_has_text_cb;
#endif
    runtime.read_clipboard_cb = ghostty_read_clipboard_cb;
    runtime.confirm_read_clipboard_cb = ghostty_confirm_read_clipboard_cb;
    runtime.write_clipboard_cb = ghostty_write_clipboard_cb;
    runtime.close_surface_cb = ghostty_close_surface_cb;

    ghostty_app_singleton = ghostty_app_new(&runtime, config);
    if (!ghostty_app_singleton) return FALSE;
    ghostty_app_set_color_scheme(ghostty_app_singleton, GHOSTTY_COLOR_SCHEME_LIGHT);
    ghostty_surface_map = g_hash_table_new(g_direct_hash, g_direct_equal);
    if (!ghostty_tick_source) ghostty_tick_source = g_timeout_add(8, ghostty_tick_cb, NULL);
    return TRUE;
}

static ghostty_input_mods_e ghostty_translate_mods(GdkModifierType modifier) {
    ghostty_input_mods_e mods = GHOSTTY_MODS_NONE;
    if (modifier & GDK_SHIFT_MASK) mods |= GHOSTTY_MODS_SHIFT;
    if (modifier & GDK_CONTROL_MASK) mods |= GHOSTTY_MODS_CTRL;
    if (modifier & GDK_ALT_MASK) mods |= GHOSTTY_MODS_ALT;
    if (modifier & GDK_SUPER_MASK) mods |= GHOSTTY_MODS_SUPER;
    return mods;
}

static ghostty_input_key_e ghostty_key_from_keyval(guint keyval) {
    if (keyval >= GDK_KEY_a && keyval <= GDK_KEY_z) return (ghostty_input_key_e)(GHOSTTY_KEY_A + (keyval - GDK_KEY_a));
    if (keyval >= GDK_KEY_A && keyval <= GDK_KEY_Z) return (ghostty_input_key_e)(GHOSTTY_KEY_A + (keyval - GDK_KEY_A));
    if (keyval >= GDK_KEY_0 && keyval <= GDK_KEY_9) return (ghostty_input_key_e)(GHOSTTY_KEY_DIGIT_0 + (keyval - GDK_KEY_0));
    switch (keyval) {
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: return GHOSTTY_KEY_ENTER;
    case GDK_KEY_Escape: return GHOSTTY_KEY_ESCAPE;
    case GDK_KEY_BackSpace: return GHOSTTY_KEY_BACKSPACE;
    case GDK_KEY_Tab: case GDK_KEY_ISO_Left_Tab: return GHOSTTY_KEY_TAB;
    case GDK_KEY_space: return GHOSTTY_KEY_SPACE;
    case GDK_KEY_Delete: return GHOSTTY_KEY_DELETE;
    case GDK_KEY_Home: return GHOSTTY_KEY_HOME;
    case GDK_KEY_End: return GHOSTTY_KEY_END;
    case GDK_KEY_Page_Up: return GHOSTTY_KEY_PAGE_UP;
    case GDK_KEY_Page_Down: return GHOSTTY_KEY_PAGE_DOWN;
    case GDK_KEY_Up: return GHOSTTY_KEY_ARROW_UP;
    case GDK_KEY_Down: return GHOSTTY_KEY_ARROW_DOWN;
    case GDK_KEY_Left: return GHOSTTY_KEY_ARROW_LEFT;
    case GDK_KEY_Right: return GHOSTTY_KEY_ARROW_RIGHT;
    case GDK_KEY_minus: return GHOSTTY_KEY_MINUS;
    case GDK_KEY_equal: return GHOSTTY_KEY_EQUAL;
    case GDK_KEY_bracketleft: return GHOSTTY_KEY_BRACKET_LEFT;
    case GDK_KEY_bracketright: return GHOSTTY_KEY_BRACKET_RIGHT;
    case GDK_KEY_backslash: return GHOSTTY_KEY_BACKSLASH;
    case GDK_KEY_semicolon: return GHOSTTY_KEY_SEMICOLON;
    case GDK_KEY_apostrophe: return GHOSTTY_KEY_QUOTE;
    case GDK_KEY_comma: return GHOSTTY_KEY_COMMA;
    case GDK_KEY_period: return GHOSTTY_KEY_PERIOD;
    case GDK_KEY_slash: return GHOSTTY_KEY_SLASH;
    case GDK_KEY_grave: return GHOSTTY_KEY_BACKQUOTE;
    case GDK_KEY_F1: return GHOSTTY_KEY_F1;
    case GDK_KEY_F2: return GHOSTTY_KEY_F2;
    case GDK_KEY_F3: return GHOSTTY_KEY_F3;
    case GDK_KEY_F4: return GHOSTTY_KEY_F4;
    case GDK_KEY_F5: return GHOSTTY_KEY_F5;
    case GDK_KEY_F6: return GHOSTTY_KEY_F6;
    case GDK_KEY_F7: return GHOSTTY_KEY_F7;
    case GDK_KEY_F8: return GHOSTTY_KEY_F8;
    case GDK_KEY_F9: return GHOSTTY_KEY_F9;
    case GDK_KEY_F10: return GHOSTTY_KEY_F10;
    case GDK_KEY_F11: return GHOSTTY_KEY_F11;
    case GDK_KEY_F12: return GHOSTTY_KEY_F12;
    default: return GHOSTTY_KEY_UNIDENTIFIED;
    }
}

static ghostty_input_key_s ghostty_build_key_event(GtkEventControllerKey *controller, ghostty_input_action_e action, guint keyval, guint keycode, GdkModifierType state, char **text_out) {
    ghostty_input_key_s event = {0};
    event.action = action;
    event.mods = ghostty_translate_mods(state);
    event.keycode = keycode;
    event.unshifted_codepoint = ghostty_key_from_keyval(keyval);
    event.composing = FALSE;
    gunichar cp = gdk_keyval_to_unicode(keyval);
    if (action == GHOSTTY_ACTION_PRESS && cp >= 0x20 && !(state & (GDK_CONTROL_MASK | GDK_ALT_MASK))) {
        char utf8[8] = {0};
        gint len = g_unichar_to_utf8(cp, utf8);
        *text_out = g_strndup(utf8, len);
        event.text = *text_out;
    }
    (void)controller;
    return event;
}


static void ghostty_update_im_cursor_location(GhosttyTerminal *term) {
    if (!term || !term->surface || !term->im_context) return;
    double x = 0, y = 0, width = 1, height = 1;
    ghostty_surface_ime_point(term->surface, &x, &y, &width, &height);
    GdkRectangle rect = {
        (int)x,
        (int)y,
        MAX(1, (int)width),
        MAX(1, (int)height)
    };
    gtk_im_context_set_cursor_location(term->im_context, &rect);
}

static void ghostty_im_commit(GtkIMContext *context, const char *text, gpointer user_data) {
    (void)context;
    GhosttyTerminal *term = user_data;
    if (!term || !term->surface || !text || !*text) return;
    ghostty_surface_text(term->surface, text, strlen(text));
    ghostty_update_im_cursor_location(term);
}

static void ghostty_im_preedit_changed(GtkIMContext *context, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term || !term->surface) return;
    char *preedit = NULL;
    gtk_im_context_get_preedit_string(context, &preedit, NULL, NULL);
    ghostty_surface_preedit(term->surface, preedit ? preedit : "", preedit ? strlen(preedit) : 0);
    g_free(preedit);
    ghostty_update_im_cursor_location(term);
}

static void ghostty_realize(GtkGLArea *area, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    gtk_gl_area_make_current(area);
    if (gtk_gl_area_get_error(area)) return;
    if (term->surface) {
#ifdef CLARC_GHOSTTY_HAS_DISPLAY_REALIZED
        ghostty_surface_display_realized(term->surface);
#endif
        gtk_gl_area_queue_render(area);
        return;
    }
    ghostty_surface_config_s config = ghostty_surface_config_new();
    term->clipboard = g_new0(GhosttyClipboardContext, 1);
    config.platform_tag = CLARC_GHOSTTY_PLATFORM_LINUX;
    config.userdata = term->clipboard;
    config.scale_factor = gtk_widget_get_scale_factor(GTK_WIDGET(area));
    config.working_directory = term->cwd;
    config.context = GHOSTTY_SURFACE_CONTEXT_WINDOW;
    term->surface = ghostty_surface_new(ghostty_app_singleton, &config);
    if (!term->surface) return;
    term->clipboard->surface = term->surface;
    g_hash_table_insert(ghostty_surface_map, term->surface, term);
    int width = gtk_widget_get_width(GTK_WIDGET(area));
    int height = gtk_widget_get_height(GTK_WIDGET(area));
    if (width > 0 && height > 0) {
        double scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
        ghostty_surface_set_content_scale(term->surface, scale, scale);
        ghostty_surface_set_size(term->surface, (uint32_t)width, (uint32_t)height);
    }
    ghostty_surface_set_color_scheme(term->surface, GHOSTTY_COLOR_SCHEME_LIGHT);
    ghostty_surface_set_focus(term->surface, TRUE);
    ghostty_surface_refresh(term->surface);
    gtk_gl_area_queue_render(area);
    gtk_widget_grab_focus(GTK_WIDGET(area));
}

static gboolean ghostty_render(GtkGLArea *area, GdkGLContext *context, gpointer user_data) {
    (void)area; (void)context;
    GhosttyTerminal *term = user_data;
    if (term->surface) {
        ghostty_surface_draw(term->surface);
        ghostty_update_im_cursor_location(term);
    }
    return TRUE;
}

static void ghostty_resize(GtkGLArea *area, int width, int height, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface || width <= 0 || height <= 0) return;
    double scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
    ghostty_surface_set_content_scale(term->surface, scale, scale);
    ghostty_surface_set_size(term->surface, (uint32_t)width, (uint32_t)height);
    gtk_gl_area_queue_render(area);
    ghostty_update_im_cursor_location(term);
}

static void ghostty_unrealize(GtkGLArea *area, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface) return;
    gtk_gl_area_make_current(area);
#ifdef CLARC_GHOSTTY_HAS_DISPLAY_REALIZED
    ghostty_surface_display_unrealized(term->surface);
#endif
}

static gboolean ghostty_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface) return GDK_EVENT_PROPAGATE;
    if (term->im_context) {
        GdkEvent *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(controller));
        if (event && gtk_im_context_filter_keypress(term->im_context, event)) return GDK_EVENT_STOP;
    }
    char *text = NULL;
    ghostty_input_key_s event = ghostty_build_key_event(controller, GHOSTTY_ACTION_PRESS, keyval, keycode, state, &text);
    gboolean consumed = ghostty_surface_key(term->surface, event);
    g_free(text);
    return consumed ? GDK_EVENT_STOP : GDK_EVENT_PROPAGATE;
}

static void ghostty_key_released(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface) return;
    char *text = NULL;
    ghostty_input_key_s event = ghostty_build_key_event(controller, GHOSTTY_ACTION_RELEASE, keyval, keycode, state, &text);
    ghostty_surface_key(term->surface, event);
    g_free(text);
}

static void ghostty_click_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data) {
    (void)n_press;
    GhosttyTerminal *term = user_data;
    gtk_widget_grab_focus(term->gl_area);
    if (!term->surface) return;
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    ghostty_input_mouse_button_e ghost_button = button == 1 ? GHOSTTY_MOUSE_LEFT : button == 2 ? GHOSTTY_MOUSE_MIDDLE : button == 3 ? GHOSTTY_MOUSE_RIGHT : GHOSTTY_MOUSE_UNKNOWN;
    ghostty_input_mods_e mods = ghostty_translate_mods(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture)));
    ghostty_surface_mouse_pos(term->surface, x, y, mods);
    ghostty_surface_mouse_button(term->surface, GHOSTTY_MOUSE_PRESS, ghost_button, mods);
}

static void ghostty_click_released(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data) {
    (void)n_press;
    GhosttyTerminal *term = user_data;
    if (!term->surface) return;
    guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    ghostty_input_mouse_button_e ghost_button = button == 1 ? GHOSTTY_MOUSE_LEFT : button == 2 ? GHOSTTY_MOUSE_MIDDLE : button == 3 ? GHOSTTY_MOUSE_RIGHT : GHOSTTY_MOUSE_UNKNOWN;
    ghostty_input_mods_e mods = ghostty_translate_mods(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture)));
    ghostty_surface_mouse_pos(term->surface, x, y, mods);
    ghostty_surface_mouse_button(term->surface, GHOSTTY_MOUSE_RELEASE, ghost_button, mods);
}

static void ghostty_motion(GtkEventControllerMotion *motion, double x, double y, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface) return;
    ghostty_input_mods_e mods = ghostty_translate_mods(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(motion)));
    ghostty_surface_mouse_pos(term->surface, x, y, mods);
}

static gboolean ghostty_scroll(GtkEventControllerScroll *scroll, double dx, double dy, gpointer user_data) {
    GhosttyTerminal *term = user_data;
    if (!term->surface) return GDK_EVENT_PROPAGATE;
    ghostty_input_mods_e mods = ghostty_translate_mods(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(scroll)));
    ghostty_surface_mouse_scroll(term->surface, -dx, -dy, mods);
    return GDK_EVENT_STOP;
}

static void ghostty_focus_enter(GtkEventControllerFocus *focus, gpointer user_data) {
    (void)focus;
    GhosttyTerminal *term = user_data;
    if (term->surface) ghostty_surface_set_focus(term->surface, TRUE);
    if (term->im_context) gtk_im_context_focus_in(term->im_context);
    ghostty_update_im_cursor_location(term);
}

static void ghostty_focus_leave(GtkEventControllerFocus *focus, gpointer user_data) {
    (void)focus;
    GhosttyTerminal *term = user_data;
    if (term->surface) ghostty_surface_set_focus(term->surface, FALSE);
    if (term->im_context) gtk_im_context_focus_out(term->im_context);
}

static void ghostty_clear_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GhosttyTerminal *term = user_data;
    if (term->surface) ghostty_surface_binding_action(term->surface, "clear_screen", strlen("clear_screen"));
}

static void ghostty_external_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GhosttyTerminal *term = user_data;
    terminal_try_external(term ? term->cwd : NULL);
}

static void ghostty_terminal_free(gpointer data) {
    GhosttyTerminal *term = data;
    if (!term) return;
    if (term->surface) {
        if (ghostty_surface_map) g_hash_table_remove(ghostty_surface_map, term->surface);
        ghostty_surface_free(term->surface);
    }
    if (term->im_context) {
        gtk_im_context_set_client_widget(term->im_context, NULL);
        g_object_unref(term->im_context);
    }
    g_free(term->clipboard);
    g_free(term->cwd);
    g_free(term);
}

static GtkWidget *clarc_ghostty_terminal_panel_new(const char *cwd, GCallback close_cb, gpointer close_data) {
    if (g_getenv("CLARC_DISABLE_GHOSTTY")) return NULL;
    if (!ghostty_init_runtime()) return NULL;

    GhosttyTerminal *term = g_new0(GhosttyTerminal, 1);
    term->cwd = g_strdup(cwd && *cwd ? cwd : g_get_home_dir());

    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(panel, "terminal-panel");
    gtk_widget_set_vexpand(panel, TRUE);
    gtk_widget_set_hexpand(panel, TRUE);
    term->panel = panel;

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(header, "terminal-header");
    GtkWidget *title = gtk_label_new("Ghostty Terminal");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_add_css_class(title, "terminal-title");
    gtk_box_append(GTK_BOX(header), title);
    term->path_label = gtk_label_new(term->cwd);
    gtk_label_set_xalign(GTK_LABEL(term->path_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(term->path_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(term->path_label, TRUE);
    gtk_widget_add_css_class(term->path_label, "terminal-path");
    gtk_box_append(GTK_BOX(header), term->path_label);
    GtkWidget *external = gtk_button_new_with_label("External");
    gtk_widget_add_css_class(external, "secondary-button");
    gtk_box_append(GTK_BOX(header), external);
    GtkWidget *clear = gtk_button_new_with_label("Clear");
    gtk_widget_add_css_class(clear, "secondary-button");
    gtk_box_append(GTK_BOX(header), clear);
    GtkWidget *close = gtk_button_new_with_label("×");
    gtk_widget_add_css_class(close, "row-delete");
    gtk_box_append(GTK_BOX(header), close);
    gtk_box_append(GTK_BOX(panel), header);

    GtkWidget *gl_area = gtk_gl_area_new();
    gtk_widget_set_hexpand(gl_area, TRUE);
    gtk_widget_set_vexpand(gl_area, TRUE);
    gtk_widget_set_focusable(gl_area, TRUE);
    gtk_widget_add_css_class(gl_area, "terminal-gl-area");
    gtk_gl_area_set_auto_render(GTK_GL_AREA(gl_area), TRUE);
    term->gl_area = gl_area;

    g_signal_connect(gl_area, "realize", G_CALLBACK(ghostty_realize), term);
    g_signal_connect(gl_area, "render", G_CALLBACK(ghostty_render), term);
    g_signal_connect(gl_area, "resize", G_CALLBACK(ghostty_resize), term);
    g_signal_connect(gl_area, "unrealize", G_CALLBACK(ghostty_unrealize), term);

    GtkEventController *keys = gtk_event_controller_key_new();
    term->im_context = gtk_im_multicontext_new();
    gtk_im_context_set_client_widget(term->im_context, gl_area);
    gtk_im_context_set_use_preedit(term->im_context, TRUE);
    gtk_event_controller_key_set_im_context(GTK_EVENT_CONTROLLER_KEY(keys), term->im_context);
    g_signal_connect(term->im_context, "commit", G_CALLBACK(ghostty_im_commit), term);
    g_signal_connect(term->im_context, "preedit-changed", G_CALLBACK(ghostty_im_preedit_changed), term);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(ghostty_key_pressed), term);
    g_signal_connect(keys, "key-released", G_CALLBACK(ghostty_key_released), term);
    gtk_widget_add_controller(gl_area, keys);

    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    g_signal_connect(click, "pressed", G_CALLBACK(ghostty_click_pressed), term);
    g_signal_connect(click, "released", G_CALLBACK(ghostty_click_released), term);
    gtk_widget_add_controller(gl_area, GTK_EVENT_CONTROLLER(click));

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(ghostty_motion), term);
    gtk_widget_add_controller(gl_area, motion);

    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
    g_signal_connect(scroll, "scroll", G_CALLBACK(ghostty_scroll), term);
    gtk_widget_add_controller(gl_area, scroll);

    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "enter", G_CALLBACK(ghostty_focus_enter), term);
    g_signal_connect(focus, "leave", G_CALLBACK(ghostty_focus_leave), term);
    gtk_widget_add_controller(gl_area, focus);

    g_signal_connect(external, "clicked", G_CALLBACK(ghostty_external_clicked), term);
    g_signal_connect(clear, "clicked", G_CALLBACK(ghostty_clear_clicked), term);
    if (close_cb) g_signal_connect(close, "clicked", close_cb, close_data);

    gtk_box_append(GTK_BOX(panel), gl_area);
    g_object_set_data_full(G_OBJECT(panel), "clarc-ghostty-terminal", term, ghostty_terminal_free);
    return panel;
}


void clarc_terminal_prepare_environment(void) {
    if (g_getenv("CLARC_DISABLE_GHOSTTY")) return;
    /* Ghostty's renderer needs a desktop OpenGL context. Do this before GTK initializes;
       otherwise GTK may choose GLES/Vulkan and the GLArea can stay blank. */
    ghostty_append_env("GDK_DISABLE", "gles-api,vulkan");
    ghostty_set_resources_env();
    ghostty_init_runtime();
}
#endif

#ifndef CLARC_WITH_GHOSTTY
void clarc_terminal_prepare_environment(void) {}
#endif

typedef struct { GtkTextBuffer *buffer; GtkWidget *view; char *text; } AppendData;

static gboolean append_output(gpointer user_data) {
    AppendData *data = user_data;
    if (GTK_IS_TEXT_BUFFER(data->buffer)) {
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(data->buffer, &end);
        gtk_text_buffer_insert(data->buffer, &end, data->text, -1);
        if (data->view && GTK_IS_TEXT_VIEW(data->view)) {
            gtk_text_buffer_get_end_iter(data->buffer, &end);
            gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(data->view), &end, 0.0, FALSE, 0.0, 0.0);
            g_object_unref(data->view);
        }
    }
    g_object_unref(data->buffer);
    g_free(data->text);
    g_free(data);
    return G_SOURCE_REMOVE;
}

static gpointer terminal_reader(gpointer user_data) {
    TerminalSession *s = terminal_session_ref(user_data);
    char buf[2048];
    for (;;) {
        g_mutex_lock(&s->mutex);
        gboolean closed = s->closed;
        int fd = s->fd;
        GtkTextBuffer *buffer = s->buffer ? g_object_ref(s->buffer) : NULL;
        GtkWidget *view = s->view ? g_object_ref(s->view) : NULL;
        g_mutex_unlock(&s->mutex);
        if (closed || fd < 0 || !buffer) {
            if (buffer) g_object_unref(buffer);
            if (view) g_object_unref(view);
            break;
        }
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) {
            g_object_unref(buffer);
            if (view) g_object_unref(view);
            break;
        }
        char *clean = terminal_filter_output(buf, n, &s->filter_state);
        if (!clean || !*clean) {
            g_free(clean);
            g_object_unref(buffer);
            if (view) g_object_unref(view);
            continue;
        }
        AppendData *data = g_new0(AppendData, 1);
        data->buffer = buffer;
        data->view = view;
        data->text = clean;
        g_main_context_invoke(NULL, append_output, data);
    }
    terminal_session_unref(s);
    return NULL;
}

static void terminal_send(GtkEntry *entry, gpointer user_data) {
    TerminalSession *s = user_data;
    const char *cmd = gtk_editable_get_text(GTK_EDITABLE(entry));
    if (!cmd || !*cmd) return;
    char *line = g_strdup_printf("%s\n", cmd);
    g_mutex_lock(&s->mutex);
    int fd = s->closed ? -1 : s->fd;
    g_mutex_unlock(&s->mutex);
    if (fd >= 0) write(fd, line, strlen(line));
    g_free(line);
    gtk_editable_set_text(GTK_EDITABLE(entry), "");
}

static void terminal_clear_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    TerminalSession *s = user_data;
    if (s && s->buffer) gtk_text_buffer_set_text(s->buffer, "", -1);
}

static void terminal_open_external_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    TerminalSession *s = user_data;
    terminal_try_external(s ? s->cwd : NULL);
}

static void terminal_window_destroy(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    TerminalSession *s = user_data;
    g_mutex_lock(&s->mutex);
    s->closed = TRUE;
    s->view = NULL;
    if (s->pid > 0) kill(s->pid, SIGHUP);
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    g_mutex_unlock(&s->mutex);
    terminal_session_unref(s);
}

static TerminalSession *terminal_session_spawn(const char *cwd) {
    TerminalSession *s = g_new0(TerminalSession, 1);
    s->fd = -1;
    s->refs = 1;
    s->cwd = g_strdup(cwd && *cwd ? cwd : g_get_home_dir());
    g_mutex_init(&s->mutex);
    char *shell = clarc_terminal_default_shell();
    pid_t pid = forkpty(&s->fd, NULL, NULL, NULL);
    if (pid == 0) {
        if (s->cwd && *s->cwd) chdir(s->cwd);
        setenv("TERM", "dumb", 1);
        setenv("NO_COLOR", "1", 1);
        setenv("CLICOLOR", "0", 1);
        execl(shell, shell, "-i", NULL);
        _exit(127);
    }
    g_free(shell);
    if (pid < 0) { terminal_session_unref(s); return NULL; }
    s->pid = pid;
    return s;
}

GtkWidget *clarc_terminal_panel_new(const char *cwd, GCallback close_cb, gpointer close_data) {
#ifdef CLARC_WITH_GHOSTTY
    GtkWidget *ghostty_panel = clarc_ghostty_terminal_panel_new(cwd, close_cb, close_data);
    if (ghostty_panel) return ghostty_panel;
#endif
    TerminalSession *s = terminal_session_spawn(cwd);
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(panel, "terminal-panel");
    gtk_widget_set_vexpand(panel, TRUE);
    gtk_widget_set_hexpand(panel, TRUE);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(header, "terminal-header");
    GtkWidget *title = gtk_label_new("Terminal");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_add_css_class(title, "terminal-title");
    gtk_box_append(GTK_BOX(header), title);
    GtkWidget *path = gtk_label_new(cwd && *cwd ? cwd : g_get_home_dir());
    gtk_label_set_xalign(GTK_LABEL(path), 0);
    gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(path, TRUE);
    gtk_widget_add_css_class(path, "terminal-path");
    gtk_box_append(GTK_BOX(header), path);
    GtkWidget *external = gtk_button_new_with_label("External");
    gtk_widget_add_css_class(external, "secondary-button");
    gtk_box_append(GTK_BOX(header), external);
    GtkWidget *clear = gtk_button_new_with_label("Clear");
    gtk_widget_add_css_class(clear, "secondary-button");
    gtk_box_append(GTK_BOX(header), clear);
    GtkWidget *close = gtk_button_new_with_label("×");
    gtk_widget_add_css_class(close, "row-delete");
    gtk_box_append(GTK_BOX(header), close);
    gtk_box_append(GTK_BOX(panel), header);

    if (!s) {
        gtk_box_append(GTK_BOX(panel), gtk_label_new("Could not start embedded terminal."));
        if (close_cb) g_signal_connect(close, "clicked", close_cb, close_data);
        return panel;
    }

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_add_css_class(scroll, "terminal-scroll");
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_CHAR);
    gtk_widget_add_css_class(view, "terminal-view");
    s->view = view;
    s->buffer = g_object_ref(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);

    s->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(s->entry), "Type a shell command and press Enter");
    gtk_widget_add_css_class(s->entry, "terminal-entry");
    g_signal_connect(s->entry, "activate", G_CALLBACK(terminal_send), s);
    g_signal_connect(external, "clicked", G_CALLBACK(terminal_open_external_clicked), s);
    g_signal_connect(clear, "clicked", G_CALLBACK(terminal_clear_clicked), s);
    if (close_cb) g_signal_connect(close, "clicked", close_cb, close_data);
    g_signal_connect(panel, "destroy", G_CALLBACK(terminal_window_destroy), s);

    gtk_box_append(GTK_BOX(panel), scroll);
    gtk_box_append(GTK_BOX(panel), s->entry);
    g_thread_unref(g_thread_new("clarc-terminal-reader", terminal_reader, s));
    return panel;
}

void clarc_terminal_open(GtkWindow *parent, const char *cwd) {
    if (terminal_try_external(cwd)) return;

    TerminalSession *s = terminal_session_spawn(cwd);
    if (!s) return;
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "Clarc Terminal");
    gtk_window_set_default_size(GTK_WINDOW(win), 900, 520);
    if (parent) gtk_window_set_transient_for(GTK_WINDOW(win), parent);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(box, 8); gtk_widget_set_margin_bottom(box, 8); gtk_widget_set_margin_start(box, 8); gtk_widget_set_margin_end(box, 8);
    GtkWidget *scroll = gtk_scrolled_window_new(); gtk_widget_set_vexpand(scroll, TRUE);
    GtkWidget *view = gtk_text_view_new(); gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE); gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    s->view = view;
    s->buffer = g_object_ref(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    s->entry = gtk_entry_new(); gtk_entry_set_placeholder_text(GTK_ENTRY(s->entry), "Type a shell command and press Enter");
    g_signal_connect(s->entry, "activate", G_CALLBACK(terminal_send), s);
    gtk_box_append(GTK_BOX(box), scroll); gtk_box_append(GTK_BOX(box), s->entry);
    gtk_window_set_child(GTK_WINDOW(win), box);
    g_signal_connect(win, "destroy", G_CALLBACK(terminal_window_destroy), s);
    g_thread_unref(g_thread_new("clarc-terminal-reader", terminal_reader, s));
    gtk_window_present(GTK_WINDOW(win));
}
