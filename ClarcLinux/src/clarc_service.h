#ifndef CLARC_SERVICE_H
#define CLARC_SERVICE_H

#include "clarc_models.h"
#include <gio/gio.h>

typedef struct _ClarcClaudeService ClarcClaudeService;

typedef void (*ClarcTextCallback)(const char *text, gpointer user_data);
typedef void (*ClarcStatusCallback)(const char *status, gboolean is_error, gpointer user_data);
typedef void (*ClarcToolCallback)(const char *tool_name, const char *tool_id, const char *summary, gpointer user_data);
typedef void (*ClarcDoneCallback)(const char *session_id, gboolean is_error, gpointer user_data);

ClarcClaudeService *clarc_claude_service_new(void);
void clarc_claude_service_free(ClarcClaudeService *service);
char *clarc_claude_find_binary(void);
char *clarc_claude_check_version(void);
gboolean clarc_claude_is_running(ClarcClaudeService *service);
void clarc_claude_cancel(ClarcClaudeService *service);
void clarc_claude_send(ClarcClaudeService *service,
                       const char *prompt,
                       const char *cwd,
                       const char *session_id,
                       const char *model,
                       const char *effort,
                       const char *permission_mode,
                       const char *hook_settings_path,
                       ClarcTextCallback on_text,
                       ClarcToolCallback on_tool,
                       ClarcStatusCallback on_status,
                       ClarcDoneCallback on_done,
                       gpointer user_data);

#endif
