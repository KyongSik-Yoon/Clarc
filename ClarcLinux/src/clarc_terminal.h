#ifndef CLARC_TERMINAL_H
#define CLARC_TERMINAL_H

#include <gtk/gtk.h>

void clarc_terminal_prepare_environment(void);
void clarc_terminal_open(GtkWindow *parent, const char *cwd);
GtkWidget *clarc_terminal_panel_new(const char *cwd, GCallback close_cb, gpointer close_data);
char *clarc_terminal_default_shell(void);
char *clarc_terminal_sanitize_output(const char *input, gssize len);
char **clarc_terminal_external_argv_for(const char *program, const char *cwd);

#endif
