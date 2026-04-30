#include "clarc_project_tools.h"
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

static gboolean hidden_or_ignored(const char *name, gboolean show_hidden) {
    if (show_hidden) return FALSE;
    const char *ignored[] = { ".git", ".build", ".swiftpm", "node_modules", ".DS_Store", "Pods", NULL };
    if (name[0] == '.') return TRUE;
    for (int i = 0; ignored[i]; i++) if (g_strcmp0(name, ignored[i]) == 0) return TRUE;
    return FALSE;
}

static int name_compare(gconstpointer a, gconstpointer b) {
    const char *sa = *(const char * const *)a;
    const char *sb = *(const char * const *)b;
    return g_utf8_collate(sa, sb);
}

static void append_tree(GString *out, const char *root, const char *prefix, int depth, int max_depth, gboolean show_hidden) {
    if (depth > max_depth) return;
    GDir *dir = g_dir_open(root, 0, NULL);
    if (!dir) return;
    GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        if (hidden_or_ignored(name, show_hidden)) continue;
        char *path = g_build_filename(root, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) { g_ptr_array_add(files, g_strdup(name)); }
        else if (g_file_test(path, G_FILE_TEST_IS_DIR)) g_ptr_array_add(dirs, g_strdup(name));
        else g_ptr_array_add(files, g_strdup(name));
        g_free(path);
    }
    g_dir_close(dir);
    g_ptr_array_sort(dirs, name_compare); g_ptr_array_sort(files, name_compare);
    for (guint group = 0; group < 2; group++) {
        GPtrArray *items = group == 0 ? dirs : files;
        for (guint i = 0; i < items->len; i++) {
            const char *item = g_ptr_array_index(items, i);
            gboolean is_dir = group == 0;
            g_string_append_printf(out, "%s%s%s\n", prefix, is_dir ? "▸ " : "  ", item);
            if (is_dir && depth < max_depth) {
                char *child = g_build_filename(root, item, NULL);
                char *next_prefix = g_strdup_printf("%s  ", prefix);
                append_tree(out, child, next_prefix, depth + 1, max_depth, show_hidden);
                g_free(next_prefix); g_free(child);
            }
        }
    }
    g_ptr_array_unref(dirs); g_ptr_array_unref(files);
}

char *clarc_file_tree_text(const char *root, gboolean show_hidden, int max_depth, GError **error) {
    if (!root || !g_file_test(root, G_FILE_TEST_IS_DIR)) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "Not a directory: %s", root ? root : "(null)");
        return NULL;
    }
    GString *out = g_string_new(NULL);
    append_tree(out, root, "", 0, max_depth < 0 ? 2 : max_depth, show_hidden);
    return g_string_free(out, FALSE);
}

void clarc_git_status_parse_line(ClarcGitStatus *status, const char *line) {
    if (!line || !*line) return;
    if (g_str_has_prefix(line, "## ")) {
        g_free(status->branch);
        const char *branch = line + 3;
        const char *dots = strstr(branch, "...");
        status->branch = dots ? g_strndup(branch, (gsize)(dots - branch)) : g_strdup(branch);
        return;
    }
    if (strlen(line) < 2) return;
    char x = line[0], y = line[1];
    if (x == '?' && y == '?') { status->untracked++; return; }
    if (x == 'A' || y == 'A') status->added++;
    if (x == 'D' || y == 'D') status->deleted++;
    if (x == 'M' || y == 'M' || x == 'R' || y == 'R' || x == 'C' || y == 'C') status->modified++;
}

ClarcGitStatus clarc_git_status_read(const char *path) {
    ClarcGitStatus status = {0};
    const char *repo_path = path ? path : ".";
    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    const char *probe_argv[] = { "git", "-C", repo_path, "rev-parse", "--is-inside-work-tree", NULL };
    char *probe = NULL; char *probe_err = NULL; int probe_status = 0;
    gboolean probe_ok = g_spawn_sync(NULL, (char **)probe_argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &probe, &probe_err, &probe_status, NULL);
    gboolean is_repo = probe_ok && probe_status == 0 && probe && g_str_has_prefix(probe, "true");
    g_free(probe);
    g_free(probe_err);
    if (!is_repo) return status;

    const char *status_argv[] = { "git", "-C", repo_path, "status", "--porcelain=v1", "--branch", NULL };
    char *out = NULL; char *err = NULL; int exit_status = 0;
    status.is_repo = TRUE;
    if (g_spawn_sync(NULL, (char **)status_argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, NULL) && exit_status == 0 && out) {
        char **lines = g_strsplit(out, "\n", -1);
        for (int i = 0; lines[i]; i++) clarc_git_status_parse_line(&status, lines[i]);
        g_strfreev(lines);
    }
    g_free(out); g_free(err);
    return status;
}

void clarc_git_status_clear(ClarcGitStatus *status) { if (status) g_free(status->branch); }

char *clarc_git_status_summary(const ClarcGitStatus *status) {
    if (!status || !status->is_repo) return g_strdup("Not a git repository");
    return g_strdup_printf("%s · M:%d A:%d D:%d ?:%d", status->branch ? status->branch : "branch", status->modified, status->added, status->deleted, status->untracked);
}

void clarc_git_worktree_free(ClarcGitWorktree *worktree) {
    if (!worktree) return;
    g_free(worktree->path);
    g_free(worktree->head);
    g_free(worktree->branch);
    g_free(worktree);
}

static char *git_toplevel_read(const char *path) {
    const char *repo_path = path ? path : ".";
    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    const char *argv[] = { "git", "-C", repo_path, "rev-parse", "--show-toplevel", NULL };
    char *out = NULL;
    char *err = NULL;
    int exit_status = 0;
    if (!g_spawn_sync(NULL, (char **)argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, NULL) || exit_status != 0 || !out) {
        g_free(out);
        g_free(err);
        return NULL;
    }
    g_free(err);
    char *trimmed = g_strstrip(out);
    char *result = *trimmed ? g_strdup(trimmed) : NULL;
    g_free(out);
    return result;
}

static gboolean paths_equal_canonical(const char *a, const char *b) {
    if (!a || !b) return FALSE;
    char *ca = g_canonicalize_filename(a, NULL);
    char *cb = g_canonicalize_filename(b, NULL);
    gboolean equal = g_strcmp0(ca, cb) == 0;
    g_free(ca);
    g_free(cb);
    return equal;
}

static char *worktree_branch_display(const char *branch) {
    if (!branch || !*branch) return NULL;
    const char *prefix = "refs/heads/";
    if (g_str_has_prefix(branch, prefix)) return g_strdup(branch + strlen(prefix));
    return g_strdup(branch);
}

void clarc_git_worktrees_parse_porcelain(GPtrArray *worktrees, const char *porcelain, const char *current_path) {
    if (!worktrees || !porcelain) return;
    char **lines = g_strsplit(porcelain, "\n", -1);
    ClarcGitWorktree *current = NULL;
    for (int i = 0; lines[i]; i++) {
        const char *line = lines[i];
        if (!*line) {
            current = NULL;
            continue;
        }
        if (g_str_has_prefix(line, "worktree ")) {
            current = g_new0(ClarcGitWorktree, 1);
            current->path = g_strdup(line + strlen("worktree "));
            current->is_current = paths_equal_canonical(current->path, current_path);
            g_ptr_array_add(worktrees, current);
        } else if (current && g_str_has_prefix(line, "HEAD ")) {
            current->head = g_strdup(line + strlen("HEAD "));
        } else if (current && g_str_has_prefix(line, "branch ")) {
            current->branch = worktree_branch_display(line + strlen("branch "));
        } else if (current && g_strcmp0(line, "bare") == 0) {
            current->is_bare = TRUE;
        } else if (current && g_strcmp0(line, "detached") == 0) {
            current->is_detached = TRUE;
        }
    }
    g_strfreev(lines);
}

GPtrArray *clarc_git_worktrees_read(const char *path) {
    GPtrArray *worktrees = g_ptr_array_new_with_free_func((GDestroyNotify)clarc_git_worktree_free);
    const char *repo_path = path ? path : ".";
    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    const char *argv[] = { "git", "-C", repo_path, "worktree", "list", "--porcelain", NULL };
    char *out = NULL;
    char *err = NULL;
    int exit_status = 0;
    if (!g_spawn_sync(NULL, (char **)argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, NULL) || exit_status != 0 || !out) {
        g_free(out);
        g_free(err);
        return worktrees;
    }
    char *current_path = git_toplevel_read(repo_path);
    clarc_git_worktrees_parse_porcelain(worktrees, out, current_path ? current_path : repo_path);
    g_free(current_path);
    g_free(out);
    g_free(err);
    return worktrees;
}

char *clarc_git_worktree_label(const ClarcGitWorktree *worktree) {
    if (!worktree || !worktree->path) return g_strdup("worktree");
    char *base = g_path_get_basename(worktree->path);
    const char *branch = worktree->branch && *worktree->branch ? worktree->branch : (worktree->is_detached ? "detached" : "worktree");
    char *label = g_strdup_printf("%s · %s", base, branch);
    g_free(base);
    return label;
}

static char *git_stdout_trimmed(const char *repo_path, const char * const argv[]) {
    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    char *out = NULL;
    char *err = NULL;
    int exit_status = 0;
    gboolean ok = g_spawn_sync(NULL, (char **)argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, NULL);
    (void)repo_path;
    g_free(err);
    if (!ok || exit_status != 0 || !out) {
        g_free(out);
        return NULL;
    }
    char *trimmed = g_strstrip(out);
    char *result = *trimmed ? g_strdup(trimmed) : NULL;
    g_free(out);
    return result;
}

static gboolean git_ref_exists(const char *repo_path, const char *ref) {
    if (!repo_path || !ref || !*ref) return FALSE;
    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    char *commit_ref = g_strdup_printf("%s^{commit}", ref);
    const char *argv[] = { "git", "-C", repo_path, "rev-parse", "--verify", "--quiet", commit_ref, NULL };
    char *out = NULL;
    char *err = NULL;
    int exit_status = 0;
    gboolean ok = g_spawn_sync(NULL, (char **)argv, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, NULL);
    g_free(out);
    g_free(err);
    g_free(commit_ref);
    return ok && exit_status == 0;
}

static char *git_current_branch_read(const char *repo_path) {
    const char *argv[] = { "git", "-C", repo_path, "rev-parse", "--abbrev-ref", "HEAD", NULL };
    char *branch = git_stdout_trimmed(repo_path, argv);
    if (g_strcmp0(branch, "HEAD") == 0) g_clear_pointer(&branch, g_free);
    return branch;
}

static char *git_default_target_read(const char *repo_path) {
    const char *head_argv[] = { "git", "-C", repo_path, "symbolic-ref", "--quiet", "--short", "refs/remotes/origin/HEAD", NULL };
    char *origin_head = git_stdout_trimmed(repo_path, head_argv);
    if (origin_head && git_ref_exists(repo_path, origin_head)) return origin_head;
    g_clear_pointer(&origin_head, g_free);

    char *current = git_current_branch_read(repo_path);
    const char *candidates[] = { "origin/main", "origin/master", "origin/develop", "main", "master", "develop", NULL };
    for (int i = 0; candidates[i]; i++) {
        if (!git_ref_exists(repo_path, candidates[i])) continue;
        if (current && g_strcmp0(current, candidates[i]) == 0) continue;
        char *target = g_strdup(candidates[i]);
        g_free(current);
        return target;
    }
    if (current && git_ref_exists(repo_path, current)) {
        char *target = g_strdup(current);
        g_free(current);
        return target;
    }
    g_free(current);
    return NULL;
}

static ClarcGitDiffFile *git_diff_file_new(const char *status, const char *path, const char *old_path) {
    ClarcGitDiffFile *file = g_new0(ClarcGitDiffFile, 1);
    file->status = g_strdup(status ? status : "");
    file->path = g_strdup(path ? path : "");
    file->old_path = old_path && *old_path ? g_strdup(old_path) : NULL;
    return file;
}

static void git_diff_file_free(ClarcGitDiffFile *file) {
    if (!file) return;
    g_free(file->status);
    g_free(file->path);
    g_free(file->old_path);
    g_free(file);
}

static void git_diff_parse_shortstat(ClarcGitDiffSummary *summary, const char *shortstat) {
    if (!summary || !shortstat) return;
    char **parts = g_strsplit(shortstat, ",", -1);
    for (int i = 0; parts[i]; i++) {
        char *part = g_strstrip(parts[i]);
        int value = atoi(part);
        if (strstr(part, "file")) summary->changed_files = value;
        else if (strstr(part, "insertion")) summary->insertions = value;
        else if (strstr(part, "deletion")) summary->deletions = value;
    }
    g_strfreev(parts);
}

static void git_diff_parse_name_status(ClarcGitDiffSummary *summary, const char *name_status) {
    if (!summary || !name_status) return;
    char **lines = g_strsplit(name_status, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        if (!*lines[i]) continue;
        char **cols = g_strsplit(lines[i], "\t", 3);
        if (cols[0] && cols[1]) {
            if ((cols[0][0] == 'R' || cols[0][0] == 'C') && cols[2]) {
                g_ptr_array_add(summary->files, git_diff_file_new(cols[0], cols[2], cols[1]));
            } else {
                g_ptr_array_add(summary->files, git_diff_file_new(cols[0], cols[1], NULL));
            }
        }
        g_strfreev(cols);
    }
    g_strfreev(lines);
}

ClarcGitDiffSummary *clarc_git_diff_summary_read(const char *path) {
    const char *repo_path = path ? path : ".";
    ClarcGitDiffSummary *summary = g_new0(ClarcGitDiffSummary, 1);
    summary->files = g_ptr_array_new_with_free_func((GDestroyNotify)git_diff_file_free);

    const char *probe_argv[] = { "git", "-C", repo_path, "rev-parse", "--is-inside-work-tree", NULL };
    char *probe = git_stdout_trimmed(repo_path, probe_argv);
    summary->is_repo = probe && g_str_has_prefix(probe, "true");
    g_free(probe);
    if (!summary->is_repo) {
        summary->error = g_strdup("Not a git repository");
        return summary;
    }

    summary->target = git_default_target_read(repo_path);
    if (!summary->target) {
        summary->error = g_strdup("No merge target found");
        return summary;
    }

    const char *base_argv[] = { "git", "-C", repo_path, "merge-base", "HEAD", summary->target, NULL };
    summary->base = git_stdout_trimmed(repo_path, base_argv);
    if (!summary->base) {
        summary->error = g_strdup_printf("Could not find merge-base with %s", summary->target);
        return summary;
    }

    const char *shortstat_argv[] = { "git", "-C", repo_path, "diff", "--shortstat", summary->base, "HEAD", NULL };
    char *shortstat = git_stdout_trimmed(repo_path, shortstat_argv);
    git_diff_parse_shortstat(summary, shortstat);
    g_free(shortstat);

    const char *name_argv[] = { "git", "-C", repo_path, "diff", "--name-status", "--find-renames", summary->base, "HEAD", NULL };
    char *name_status = git_stdout_trimmed(repo_path, name_argv);
    git_diff_parse_name_status(summary, name_status);
    g_free(name_status);
    return summary;
}

void clarc_git_diff_summary_free(ClarcGitDiffSummary *summary) {
    if (!summary) return;
    g_free(summary->target);
    g_free(summary->base);
    g_free(summary->error);
    if (summary->files) g_ptr_array_unref(summary->files);
    g_free(summary);
}

char *clarc_git_diff_file_patch_read(const char *repo_path, const char *base, const ClarcGitDiffFile *file, GError **error) {
    if (!repo_path || !*repo_path || !base || !*base || !file || !file->path || !*file->path) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Missing repository, base, or file path");
        return NULL;
    }

    GPtrArray *argv = g_ptr_array_new();
    g_ptr_array_add(argv, "git");
    g_ptr_array_add(argv, "-C");
    g_ptr_array_add(argv, (char *)repo_path);
    g_ptr_array_add(argv, "diff");
    g_ptr_array_add(argv, "--no-color");
    g_ptr_array_add(argv, "--no-ext-diff");
    g_ptr_array_add(argv, "--find-renames");
    g_ptr_array_add(argv, "--unified=80");
    g_ptr_array_add(argv, (char *)base);
    g_ptr_array_add(argv, "HEAD");
    g_ptr_array_add(argv, "--");
    if (file->old_path && *file->old_path) g_ptr_array_add(argv, file->old_path);
    g_ptr_array_add(argv, file->path);
    g_ptr_array_add(argv, NULL);

    const char *envp[] = { "GIT_TERMINAL_PROMPT=0", "GIT_OPTIONAL_LOCKS=0", "GIT_PAGER=", "PAGER=", NULL };
    char *out = NULL;
    char *err = NULL;
    int exit_status = 0;
    gboolean ok = g_spawn_sync(NULL, (char **)argv->pdata, (char **)envp, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &exit_status, error);
    g_ptr_array_unref(argv);
    if (!ok) {
        g_free(out);
        g_free(err);
        return NULL;
    }
    if (exit_status != 0) {
        char *message = err && *g_strstrip(err) ? g_strdup(g_strstrip(err)) : g_strdup("git diff failed");
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s", message);
        g_free(message);
        g_free(out);
        g_free(err);
        return NULL;
    }
    g_free(err);
    return out ? out : g_strdup("");
}
