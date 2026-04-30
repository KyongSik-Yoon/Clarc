#ifndef CLARC_PERSISTENCE_H
#define CLARC_PERSISTENCE_H

#include "clarc_models.h"
#include <glib.h>

typedef struct {
    char *base_dir;
    char *projects_path;
} ClarcPersistence;

ClarcPersistence *clarc_persistence_new(void);
void clarc_persistence_free(ClarcPersistence *persistence);
gboolean clarc_persistence_save_projects(ClarcPersistence *persistence, GPtrArray *projects, GError **error);
GPtrArray *clarc_persistence_load_projects(ClarcPersistence *persistence);
gboolean clarc_persistence_save_session(ClarcPersistence *persistence, const ClarcSession *session, GError **error);
GPtrArray *clarc_persistence_load_sessions(ClarcPersistence *persistence, const char *project_id);
gboolean clarc_persistence_delete_session(ClarcPersistence *persistence, const char *project_id, const char *session_id, GError **error);
gboolean clarc_persistence_delete_project_sessions(ClarcPersistence *persistence, const char *project_id, GError **error);

#endif
