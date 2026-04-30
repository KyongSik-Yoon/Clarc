#ifndef CLARC_SECRET_H
#define CLARC_SECRET_H

#include <glib.h>

gboolean clarc_secret_store_github_token(const char *token, GError **error);
char *clarc_secret_load_github_token(GError **error);
gboolean clarc_secret_delete_github_token(GError **error);
const char *clarc_secret_backend_name(void);

#endif
