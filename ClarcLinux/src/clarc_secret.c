#include "clarc_secret.h"
#include <libsecret/secret.h>
#include <glib/gstdio.h>

static const SecretSchema clarc_schema = {
    "com.idealapp.Clarc", SECRET_SCHEMA_NONE,
    { {"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {"NULL", 0} },
    0, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static char *fallback_path(void) {
    char *dir = g_build_filename(g_get_user_data_dir(), "Clarc", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *path = g_build_filename(dir, "github_token", NULL);
    g_free(dir);
    return path;
}

const char *clarc_secret_backend_name(void) { return "libsecret-with-file-fallback"; }

static gboolean libsecret_disabled(void) {
    return g_strcmp0(g_getenv("CLARC_DISABLE_LIBSECRET"), "1") == 0;
}

gboolean clarc_secret_store_github_token(const char *token, GError **error) {
    if (!token) token = "";
    if (!libsecret_disabled()) {
        GError *local = NULL;
        if (secret_password_store_sync(&clarc_schema, SECRET_COLLECTION_DEFAULT, "Clarc GitHub Token", token, NULL, &local, "account", "github", NULL)) return TRUE;
        g_clear_error(&local);
    }
    char *path = fallback_path();
    gboolean ok = g_file_set_contents(path, token, -1, error);
    if (ok) g_chmod(path, 0600);
    g_free(path);
    return ok;
}

char *clarc_secret_load_github_token(GError **error) {
    if (!libsecret_disabled()) {
        GError *local = NULL;
        char *token = secret_password_lookup_sync(&clarc_schema, NULL, &local, "account", "github", NULL);
        if (token) return token;
        g_clear_error(&local);
    }
    char *path = fallback_path();
    char *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, error)) g_clear_error(error);
    g_free(path);
    return contents;
}

gboolean clarc_secret_delete_github_token(GError **error) {
    if (!libsecret_disabled()) {
        GError *local = NULL;
        secret_password_clear_sync(&clarc_schema, NULL, &local, "account", "github", NULL);
        g_clear_error(&local);
    }
    char *path = fallback_path();
    if (g_file_test(path, G_FILE_TEST_EXISTS) && g_remove(path) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "Failed to remove token fallback");
        g_free(path);
        return FALSE;
    }
    g_free(path);
    return TRUE;
}
