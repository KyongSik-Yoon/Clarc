#ifndef CLARC_PROJECT_TOOLS_H
#define CLARC_PROJECT_TOOLS_H

#include <glib.h>

typedef struct {
    int modified;
    int added;
    int deleted;
    int untracked;
    char *branch;
    gboolean is_repo;
} ClarcGitStatus;

typedef struct {
    char *path;
    char *head;
    char *branch;
    gboolean is_bare;
    gboolean is_detached;
    gboolean is_current;
} ClarcGitWorktree;

typedef struct {
    char *status;
    char *path;
    char *old_path;
} ClarcGitDiffFile;

typedef struct {
    gboolean is_repo;
    char *target;
    char *base;
    int changed_files;
    int insertions;
    int deletions;
    GPtrArray *files;
    char *error;
} ClarcGitDiffSummary;

char *clarc_file_tree_text(const char *root, gboolean show_hidden, int max_depth, GError **error);
ClarcGitStatus clarc_git_status_read(const char *path);
void clarc_git_status_clear(ClarcGitStatus *status);
char *clarc_git_status_summary(const ClarcGitStatus *status);
void clarc_git_status_parse_line(ClarcGitStatus *status, const char *line);
GPtrArray *clarc_git_worktrees_read(const char *path);
void clarc_git_worktree_free(ClarcGitWorktree *worktree);
char *clarc_git_worktree_label(const ClarcGitWorktree *worktree);
void clarc_git_worktrees_parse_porcelain(GPtrArray *worktrees, const char *porcelain, const char *current_path);
ClarcGitDiffSummary *clarc_git_diff_summary_read(const char *path);
void clarc_git_diff_summary_free(ClarcGitDiffSummary *summary);
char *clarc_git_diff_file_patch_read(const char *repo_path, const char *base, const ClarcGitDiffFile *file, GError **error);

#endif
