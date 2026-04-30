#include "clarc_markup.h"
#include "clarc_permission.h"
#include "clarc_project_tools.h"
#include "clarc_prompt_context.h"
#include "clarc_persistence.h"
#include "clarc_service.h"
#include "clarc_secret.h"
#include "clarc_terminal.h"
#include <glib.h>
#include <string.h>
#include <glib/gstdio.h>
#include <pango/pango.h>

extern void clarc_claude_service_set_test_callbacks(ClarcClaudeService *service, ClarcTextCallback on_text, gpointer user_data);
extern void clarc_claude_service_set_test_tool_callback(ClarcClaudeService *service, ClarcToolCallback on_tool, gpointer user_data);
extern void clarc_claude_service_parse_test_line(ClarcClaudeService *service, const char *line);

static void test_permission_bash(void) {
    g_assert_true(clarc_permission_bash_is_safe_read_only("git status && rg Clarc"));
    g_assert_true(clarc_permission_bash_is_safe_read_only("find . -maxdepth 2 | sort"));
    g_assert_false(clarc_permission_bash_is_safe_read_only("git reset --hard"));
    g_assert_false(clarc_permission_bash_is_safe_read_only("npm install"));
    g_assert_false(clarc_permission_bash_is_safe_read_only("cat README.md > out.txt"));
}

static void test_permission_settings(void) {
    ClarcPermissionServer *server = clarc_permission_server_new(NULL);
    g_assert_true(clarc_permission_server_start(server, NULL));
    char *settings = clarc_permission_server_generate_settings(server);
    g_assert_nonnull(strstr(settings, "PreToolUse"));
    g_assert_nonnull(strstr(settings, "127.0.0.1"));
    g_free(settings);
    clarc_permission_server_free(server);
}

static void test_markup(void) {
    char *markup = clarc_markdown_to_pango("# Title\n**bold** and `code`\n- item");
    g_assert_nonnull(strstr(markup, "Title"));
    g_assert_nonnull(strstr(markup, "<b>bold</b>"));
    g_assert_nonnull(strstr(markup, "<tt>code</tt>"));
    g_free(markup);
}

static void test_markup_utf8_is_valid_pango(void) {
    char *markup = clarc_markdown_to_pango("네, 잘 나옵니다! 뭐 도와드릴까요? `한글` **강조**");
    GError *error = NULL;
    gboolean ok = pango_parse_markup(markup, -1, 0, NULL, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(ok);
    g_free(markup);
}


static void test_markup_renders_tables_and_task_lists(void) {
    const char *markdown =
        "## 변경 요약\n"
        "- [x] 빌드 통과\n"
        "1. 첫 번째 항목\n"
        "| 파일 | 변경 |\n"
        "|------|------|\n"
        "| ActiveService.kt | 상세 응답 추가 |\n"
        "Tool: Bash (toolu_123)";
    char *markup = clarc_markdown_to_pango(markdown);
    g_assert_nonnull(strstr(markup, "size='x-large'"));
    g_assert_nonnull(strstr(markup, "✓"));
    g_assert_nonnull(strstr(markup, "<tt>"));
    g_assert_nonnull(strstr(markup, "ActiveService.kt"));
    g_assert_null(strstr(markup, "|------|------|"));
    g_assert_nonnull(strstr(markup, "↳ Tool: Bash"));
    GError *error = NULL;
    gboolean ok = pango_parse_markup(markup, -1, 0, NULL, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(ok);
    g_free(markup);
}

static void test_git_parse(void) {
    ClarcGitStatus status = {0};
    clarc_git_status_parse_line(&status, "## main...origin/main");
    clarc_git_status_parse_line(&status, " M src/main.c");
    clarc_git_status_parse_line(&status, "A  new.c");
    clarc_git_status_parse_line(&status, " D gone.c");
    clarc_git_status_parse_line(&status, "?? extra.c");
    g_assert_cmpstr(status.branch, ==, "main");
    g_assert_cmpint(status.modified, ==, 1);
    g_assert_cmpint(status.added, ==, 1);
    g_assert_cmpint(status.deleted, ==, 1);
    g_assert_cmpint(status.untracked, ==, 1);
    clarc_git_status_clear(&status);
}

static void test_git_worktree_parse_porcelain(void) {
    const char *porcelain =
        "worktree /repo/main\n"
        "HEAD 1111111111111111111111111111111111111111\n"
        "branch refs/heads/main\n"
        "\n"
        "worktree /repo/feature\n"
        "HEAD 2222222222222222222222222222222222222222\n"
        "branch refs/heads/feature/demo\n"
        "\n";
    GPtrArray *worktrees = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_git_worktree_free);
    clarc_git_worktrees_parse_porcelain(worktrees, porcelain, "/repo/feature");
    g_assert_cmpint(worktrees->len, ==, 2);
    ClarcGitWorktree *main_wt = g_ptr_array_index(worktrees, 0);
    ClarcGitWorktree *feature_wt = g_ptr_array_index(worktrees, 1);
    g_assert_cmpstr(main_wt->branch, ==, "main");
    g_assert_false(main_wt->is_current);
    g_assert_cmpstr(feature_wt->branch, ==, "feature/demo");
    g_assert_true(feature_wt->is_current);
    char *label = clarc_git_worktree_label(feature_wt);
    g_assert_nonnull(strstr(label, "feature"));
    g_assert_nonnull(strstr(label, "feature/demo"));
    g_free(label);
    g_ptr_array_unref(worktrees);
}



static void test_prompt_context_expands_at_file(void) {
    char *tmp = g_dir_make_tmp("clarc-context-XXXXXX", NULL);
    char *file = g_build_filename(tmp, "note.txt", NULL);
    g_file_set_contents(file, "hello context", -1, NULL);
    char *expanded = clarc_prompt_context_expand("summarize @note.txt", tmp);
    g_assert_nonnull(strstr(expanded, "Attached context resolved from @ mentions"));
    g_assert_nonnull(strstr(expanded, "hello context"));
    g_free(expanded);
    g_remove(file);
    g_rmdir(tmp);
    g_free(file);
    g_free(tmp);
}

static void test_prompt_context_expands_slash_command(void) {
    char *tmp = g_dir_make_tmp("clarc-command-XXXXXX", NULL);
    char *claude = g_build_filename(tmp, ".claude", NULL);
    char *commands = g_build_filename(claude, "commands", NULL);
    g_mkdir(claude, 0700);
    g_mkdir(commands, 0700);
    char *cmd_file = g_build_filename(commands, "review.md", NULL);
    g_file_set_contents(cmd_file, "Review carefully with repo context.", -1, NULL);
    char *expanded = clarc_prompt_context_expand("/review src/main.c", tmp);
    g_assert_nonnull(strstr(expanded, "User invoked /review"));
    g_assert_nonnull(strstr(expanded, "Review carefully with repo context."));
    g_assert_nonnull(strstr(expanded, "Original user input"));
    g_free(expanded);
    g_remove(cmd_file);
    g_rmdir(commands);
    g_rmdir(claude);
    g_rmdir(tmp);
    g_free(cmd_file);
    g_free(commands);
    g_free(claude);
    g_free(tmp);
}

static void test_prompt_context_expands_project_claude_skill(void) {
    char *tmp = g_dir_make_tmp("clarc-claude-skill-XXXXXX", NULL);
    char *claude = g_build_filename(tmp, ".claude", NULL);
    char *skills = g_build_filename(claude, "skills", NULL);
    char *skill_dir = g_build_filename(skills, "reviewer", NULL);
    g_mkdir(claude, 0700);
    g_mkdir(skills, 0700);
    g_mkdir(skill_dir, 0700);
    char *skill_file = g_build_filename(skill_dir, "SKILL.md", NULL);
    g_file_set_contents(skill_file, "Use the project Claude skill definition.", -1, NULL);
    char *expanded = clarc_prompt_context_expand("/reviewer src/main.c", tmp);
    g_assert_nonnull(strstr(expanded, "User invoked /reviewer"));
    g_assert_nonnull(strstr(expanded, "Use the project Claude skill definition."));
    g_assert_nonnull(strstr(expanded, "Original user input"));
    g_free(expanded);
    g_remove(skill_file);
    g_rmdir(skill_dir);
    g_rmdir(skills);
    g_rmdir(claude);
    g_rmdir(tmp);
    g_free(skill_file);
    g_free(skill_dir);
    g_free(skills);
    g_free(claude);
    g_free(tmp);
}

static void test_git_status_detects_real_repository(void) {
    char *tmp = g_dir_make_tmp("clarc-git-XXXXXX", NULL);
    char *quoted = g_shell_quote(tmp);
    char *cmd = g_strdup_printf("git -C %s init -q", quoted);
    int status_code = 1;
    gboolean spawned = g_spawn_command_line_sync(cmd, NULL, NULL, &status_code, NULL);
    if (!spawned || status_code != 0) {
        g_test_skip("git init unavailable");
    } else {
        ClarcGitStatus status = clarc_git_status_read(tmp);
        g_assert_true(status.is_repo);
        clarc_git_status_clear(&status);
    }
    g_free(cmd);
    g_free(quoted);
    g_rmdir(tmp);
    g_free(tmp);
}

static gboolean run_shell_ok(const char *cmd) {
    int status_code = 1;
    char *quoted = g_shell_quote(cmd);
    char *shell_cmd = g_strdup_printf("sh -c %s", quoted);
    gboolean ok = g_spawn_command_line_sync(shell_cmd, NULL, NULL, &status_code, NULL) && status_code == 0;
    g_free(shell_cmd);
    g_free(quoted);
    return ok;
}

static void test_git_diff_summary_against_default_target(void) {
    char *tmp = g_dir_make_tmp("clarc-git-diff-XXXXXX", NULL);
    char *quoted = g_shell_quote(tmp);
    char *cmd = g_strdup_printf("git -C %s init -q -b main", quoted);
    if (!run_shell_ok(cmd)) {
        g_free(cmd);
        cmd = g_strdup_printf("git -C %s init -q && git -C %s checkout -q -b main", quoted, quoted);
        if (!run_shell_ok(cmd)) {
            g_test_skip("git init unavailable");
            g_free(cmd);
            g_free(quoted);
            g_rmdir(tmp);
            g_free(tmp);
            return;
        }
    }
    g_free(cmd);

    char *file = g_build_filename(tmp, "app.txt", NULL);
    g_file_set_contents(file, "one\n", -1, NULL);
    cmd = g_strdup_printf("git -C %s config user.email clarc@example.invalid && git -C %s config user.name Clarc && git -C %s add app.txt && git -C %s commit -q -m init && git -C %s checkout -q -b feature", quoted, quoted, quoted, quoted, quoted);
    if (!run_shell_ok(cmd)) {
        g_test_skip("git commit unavailable");
        g_free(cmd);
        g_remove(file);
        g_free(file);
        g_free(quoted);
        g_rmdir(tmp);
        g_free(tmp);
        return;
    }
    g_free(cmd);

    g_file_set_contents(file, "one\ntwo\n", -1, NULL);
    char *new_file = g_build_filename(tmp, "new.txt", NULL);
    g_file_set_contents(new_file, "new\n", -1, NULL);
    cmd = g_strdup_printf("git -C %s add app.txt new.txt && git -C %s commit -q -m feature", quoted, quoted);
    if (!run_shell_ok(cmd)) {
        g_test_skip("git commit unavailable");
        g_free(cmd);
        g_remove(new_file);
        g_remove(file);
        g_free(new_file);
        g_free(file);
        g_free(quoted);
        g_rmdir(tmp);
        g_free(tmp);
        return;
    }
    g_free(cmd);

    ClarcGitDiffSummary *diff = clarc_git_diff_summary_read(tmp);
    g_assert_true(diff->is_repo);
    g_assert_cmpstr(diff->target, ==, "main");
    g_assert_cmpint(diff->changed_files, ==, 2);
    g_assert_cmpint(diff->files->len, ==, 2);
    ClarcGitDiffFile *app_diff = NULL;
    for (guint i = 0; i < diff->files->len; i++) {
        ClarcGitDiffFile *candidate = g_ptr_array_index(diff->files, i);
        if (g_strcmp0(candidate->path, "app.txt") == 0) app_diff = candidate;
    }
    g_assert_nonnull(app_diff);
    char *patch = clarc_git_diff_file_patch_read(tmp, diff->base, app_diff, NULL);
    g_assert_nonnull(strstr(patch, "+++ b/app.txt"));
    g_assert_nonnull(strstr(patch, "+two"));
    g_free(patch);
    clarc_git_diff_summary_free(diff);

    char *rm_cmd = g_strdup_printf("rm -rf -- %s", quoted);
    g_spawn_command_line_sync(rm_cmd, NULL, NULL, NULL, NULL);
    g_free(rm_cmd);
    g_free(new_file);
    g_free(file);
    g_free(quoted);
    g_free(tmp);
}

static void test_file_tree(void) {
    char *tmp = g_dir_make_tmp("clarc-tree-XXXXXX", NULL);
    char *dir = g_build_filename(tmp, "dir", NULL);
    g_mkdir(dir, 0700);
    char *file = g_build_filename(tmp, "file.txt", NULL);
    g_file_set_contents(file, "x", -1, NULL);
    char *tree = clarc_file_tree_text(tmp, FALSE, 2, NULL);
    g_assert_nonnull(strstr(tree, "dir"));
    g_assert_nonnull(strstr(tree, "file.txt"));
    g_free(tree); g_remove(file); g_rmdir(dir); g_rmdir(tmp); g_free(file); g_free(dir); g_free(tmp);
}

static void test_secret_fallback(void) {
    g_assert_true(clarc_secret_store_github_token("tok-한글", NULL));
    char *token = clarc_secret_load_github_token(NULL);
    g_assert_cmpstr(token, ==, "tok-한글");
    g_free(token);
    g_assert_true(clarc_secret_delete_github_token(NULL));
}

static void test_terminal_shell(void) {
    char *shell = clarc_terminal_default_shell();
    g_assert_nonnull(shell);
    g_assert_cmpint(strlen(shell), >, 0);
    g_free(shell);
}

static void test_terminal_sanitizes_ansi_output(void) {
    const char raw[] =
        "\033[1;34mblue\033[0m\r\n"
        "\033]7;file://host/home/sam/project\033\\"
        "plain\033[?2004h\r\n"
        "abc\b!";
    char *clean = clarc_terminal_sanitize_output(raw, -1);
    g_assert_nonnull(clean);
    g_assert_null(strstr(clean, "\033"));
    g_assert_null(strstr(clean, "[1;34m"));
    g_assert_null(strstr(clean, "file://host"));
    g_assert_nonnull(strstr(clean, "blue\nplain\nab!"));
    g_free(clean);
}

static void test_terminal_external_argv_for_known_emulators(void) {
    char **ghostty = clarc_terminal_external_argv_for("ghostty", "/tmp/project");
    g_assert_cmpstr(ghostty[0], ==, "ghostty");
    g_assert_cmpstr(ghostty[1], ==, "--working-directory=/tmp/project");
    g_assert_null(ghostty[2]);
    g_strfreev(ghostty);

    char **kitty = clarc_terminal_external_argv_for("kitty", "/tmp/project");
    g_assert_cmpstr(kitty[0], ==, "kitty");
    g_assert_cmpstr(kitty[1], ==, "--directory");
    g_assert_cmpstr(kitty[2], ==, "/tmp/project");
    g_assert_null(kitty[3]);
    g_strfreev(kitty);

    char **xterm = clarc_terminal_external_argv_for("xterm", "/tmp/project");
    g_assert_cmpstr(xterm[0], ==, "xterm");
    g_assert_cmpstr(xterm[1], ==, "-e");
    g_assert_nonnull(strstr(xterm[4], "cd \"$1\""));
    g_assert_cmpstr(xterm[6], ==, "/tmp/project");
    g_assert_null(xterm[7]);
    g_strfreev(xterm);
}


static void test_session_copy_text_formats_transcript(void) {
    ClarcSession *session = clarc_session_new("project-a", "sonnet", "auto", "default");
    clarc_session_add_message(session, clarc_message_new("user", "안녕", FALSE));
    clarc_session_add_message(session, clarc_message_new("assistant", "Hello", FALSE));
    char *text = clarc_session_copy_text(session);
    g_assert_cmpstr(text, ==, "[Me] 안녕\n\n[Claude] Hello");
    g_free(text);
    clarc_session_free(session);
}

static void test_session_persistence_keeps_claude_session_separate(void) {
    ClarcPersistence *p = clarc_persistence_new();
    ClarcSession *s = clarc_session_new("project-a", "sonnet", "auto", "default");
    char *local_id = g_strdup(s->id);
    s->claude_session_id = g_strdup("claude-session-123");
    clarc_session_add_message(s, clarc_message_new("user", "hi", FALSE));
    g_assert_true(clarc_persistence_save_session(p, s, NULL));
    GPtrArray *loaded = clarc_persistence_load_sessions(p, "project-a");
    g_assert_cmpint(loaded->len, ==, 1);
    ClarcSession *roundtrip = g_ptr_array_index(loaded, 0);
    g_assert_cmpstr(roundtrip->id, ==, local_id);
    g_assert_cmpstr(roundtrip->claude_session_id, ==, "claude-session-123");
    g_ptr_array_unref(loaded);
    g_assert_true(clarc_persistence_delete_session(p, "project-a", local_id, NULL));
    loaded = clarc_persistence_load_sessions(p, "project-a");
    g_assert_cmpint(loaded->len, ==, 0);
    g_ptr_array_unref(loaded);
    g_assert_true(clarc_persistence_delete_project_sessions(p, "project-a", NULL));
    clarc_session_free(s);
    clarc_persistence_free(p);
    g_free(local_id);
}

static void collect_text_cb(const char *text, gpointer user_data) {
    g_string_append(user_data, text);
}


static void collect_tool_cb(const char *tool_name, const char *tool_id, const char *summary, gpointer user_data) {
    g_string_printf(user_data, "%s|%s|%s", tool_name ? tool_name : "", tool_id ? tool_id : "", summary ? summary : "");
}

static void test_service_summarizes_tool_input(void) {
    ClarcClaudeService *service = clarc_claude_service_new();
    GString *out = g_string_new("");
    clarc_claude_service_set_test_tool_callback(service, collect_tool_cb, out);
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_start\",\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_123\",\"name\":\"Bash\",\"input\":{}}}}");
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"command\\\":\\\"make test\\\",\\\"description\\\":\\\"Run unit tests\\\"}\"}}}");
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_stop\"}}");
    g_assert_cmpstr(out->str, ==, "Bash|toolu_123|Run unit tests — `make test`");
    g_string_free(out, TRUE);
    clarc_claude_service_free(service);
}

static void test_service_avoids_partial_and_assistant_duplicate_text(void) {
    ClarcClaudeService *service = clarc_claude_service_new();
    GString *out = g_string_new("");
    clarc_claude_service_set_test_callbacks(service, collect_text_cb, out);
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"message_start\",\"message\":{\"content\":[]}}}");
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"Hi\"}}}");
    clarc_claude_service_parse_test_line(service, "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\" there\"}}}");
    clarc_claude_service_parse_test_line(service, "{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Hi there\"}]}}");
    g_assert_cmpstr(out->str, ==, "Hi there");
    g_string_free(out, TRUE);
    clarc_claude_service_free(service);
}

int main(int argc, char **argv) {
    char *secret_tmp = g_dir_make_tmp("clarc-secret-XXXXXX", NULL);
    g_setenv("XDG_DATA_HOME", secret_tmp, TRUE);
    g_setenv("CLARC_DISABLE_LIBSECRET", "1", TRUE);
    g_free(secret_tmp);
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/permission/bash", test_permission_bash);
    g_test_add_func("/permission/settings", test_permission_settings);
    g_test_add_func("/markup/basic", test_markup);
    g_test_add_func("/markup/utf8-valid-pango", test_markup_utf8_is_valid_pango);
    g_test_add_func("/markup/tables-and-task-lists", test_markup_renders_tables_and_task_lists);
    g_test_add_func("/prompt-context/at-file", test_prompt_context_expands_at_file);
    g_test_add_func("/prompt-context/slash-command", test_prompt_context_expands_slash_command);
    g_test_add_func("/prompt-context/project-claude-skill", test_prompt_context_expands_project_claude_skill);
    g_test_add_func("/git/parse", test_git_parse);
    g_test_add_func("/git/worktree-parse", test_git_worktree_parse_porcelain);
    g_test_add_func("/git/status-detects-real-repo", test_git_status_detects_real_repository);
    g_test_add_func("/git/diff-summary-default-target", test_git_diff_summary_against_default_target);
    g_test_add_func("/file-tree/basic", test_file_tree);
    g_test_add_func("/secret/roundtrip", test_secret_fallback);
    g_test_add_func("/terminal/shell", test_terminal_shell);
    g_test_add_func("/terminal/sanitize-ansi-output", test_terminal_sanitizes_ansi_output);
    g_test_add_func("/terminal/external-argv", test_terminal_external_argv_for_known_emulators);
    g_test_add_func("/persistence/claude-session-id", test_session_persistence_keeps_claude_session_separate);
    g_test_add_func("/session/copy-text", test_session_copy_text_formats_transcript);
    g_test_add_func("/service/no-duplicate-text", test_service_avoids_partial_and_assistant_duplicate_text);
    g_test_add_func("/service/tool-summary", test_service_summarizes_tool_input);
    return g_test_run();
}
