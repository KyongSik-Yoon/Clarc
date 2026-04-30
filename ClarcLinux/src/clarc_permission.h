#ifndef CLARC_PERMISSION_H
#define CLARC_PERMISSION_H

#include <gtk/gtk.h>

typedef struct _ClarcPermissionServer ClarcPermissionServer;

ClarcPermissionServer *clarc_permission_server_new(GtkWindow *parent);
void clarc_permission_server_free(ClarcPermissionServer *server);
gboolean clarc_permission_server_start(ClarcPermissionServer *server, GError **error);
void clarc_permission_server_refresh_run_token(ClarcPermissionServer *server);
void clarc_permission_server_set_project_key(ClarcPermissionServer *server, const char *project_key);
char *clarc_permission_server_write_settings_file(ClarcPermissionServer *server, GError **error);
guint16 clarc_permission_server_port(ClarcPermissionServer *server);
gboolean clarc_permission_bash_is_safe_read_only(const char *command);
char *clarc_permission_server_generate_settings(ClarcPermissionServer *server);

#endif
