#ifndef CLARC_MODELS_H
#define CLARC_MODELS_H

#include <glib.h>

typedef struct {
    char *id;
    char *name;
    char *path;
    char *github_repo;
    char *last_session_id;
} ClarcProject;

typedef struct {
    char *id;
    char *role;
    char *content;
    gboolean is_error;
    gboolean is_complete;
    double timestamp_ref;
} ClarcMessage;

typedef struct {
    char *id;
    char *claude_session_id;
    char *project_id;
    char *title;
    GPtrArray *messages; /* ClarcMessage* */
    double created_at_ref;
    double updated_at_ref;
    gboolean is_pinned;
    char *model;
    char *effort;
    char *permission_mode;
} ClarcSession;

double clarc_now_reference_date(void);
char *clarc_new_uuid(void);
ClarcProject *clarc_project_new(const char *name, const char *path);
void clarc_project_free(ClarcProject *project);
ClarcMessage *clarc_message_new(const char *role, const char *content, gboolean is_error);
void clarc_message_append(ClarcMessage *message, const char *text);
void clarc_message_free(ClarcMessage *message);
ClarcSession *clarc_session_new(const char *project_id, const char *model, const char *effort, const char *permission_mode);
void clarc_session_add_message(ClarcSession *session, ClarcMessage *message);
char *clarc_session_copy_text(ClarcSession *session);
void clarc_session_free(ClarcSession *session);

#endif
