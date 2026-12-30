#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * srlogcat - SwipeReaper Flyme event adapter
 *
 * swipereaperd listens to "logcat -b events -v threadtime,uid" and only understands
 * the AOSP Recents dismissal sequence:
 *   am_finish_activity: [userId,token,taskId,component,remove-task]   <- request
 *   am_destroy_activity: [userId,token,taskId,component,finish-imm:remove-task]
 *   wm_task_removed: [taskId,removeAppToken: last token]              <- cleanup
 *   wm_task_removed: [taskId,remove-task]                            <- removal
 *
 * Flyme/Flyme OS instead reports a card dismissal as:
 *   am_finish_activity: [userId,token,taskId,component,clear-task-index]
 *   wm_task_removed: [taskId,removeAppToken: last token]
 *   wm_task_removed: [taskId,removeTask]
 *
 * This wrapper translates only that Flyme dismissal signature so the daemon
 * sees the AOSP sequence it was built for:
 *   - "clear-task-index" -> "remove-task" on the finish event of a dismissed
 *     card, which is what marks the removal request;
 *   - "removeTask" -> "remove-task" on the task removal event of the very
 *     same task id.
 *
 * Both rewrites are gated on the task id seen in a "clear-task-index" finish
 * event, so every other removal (closing the Recents UI, app-request, token
 * cleanup, ...) is passed through untouched and stays ignored by the daemon.
 */

static volatile sig_atomic_t g_stopping = 0;
static pid_t g_child = -1;

static void on_term(int sig) {
    (void)sig;
    g_stopping = 1;
    if (g_child > 0) kill(g_child, SIGKILL);
}

#define MARK_TTL_MS 20000
#define MARK_MAX 128

struct mark { int task; long long ts; };
static struct mark g_marks[MARK_MAX];
static int g_mark_count = 0;

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void mark_add(int task) {
    long long now = now_ms();
    int j = 0;
    for (int i = 0; i < g_mark_count; i++) {
        if (now - g_marks[i].ts <= MARK_TTL_MS) g_marks[j++] = g_marks[i];
    }
    g_mark_count = j;
    if (g_mark_count == MARK_MAX) {
        memmove(g_marks, g_marks + 1, sizeof(g_marks[0]) * (MARK_MAX - 1));
        g_mark_count = MARK_MAX - 1;
    }
    g_marks[g_mark_count].task = task;
    g_marks[g_mark_count].ts = now;
    g_mark_count++;
}

static int mark_has(int task) {
    long long now = now_ms();
    for (int i = 0; i < g_mark_count; i++) {
        if (g_marks[i].task == task && now - g_marks[i].ts <= MARK_TTL_MS) return 1;
    }
    return 0;
}

#define MAX_FIELDS 16

struct fields {
    const char *start[MAX_FIELDS];
    size_t len[MAX_FIELDS];
    int n;
};

/* Parses "[a,b,c]" starting at the opening bracket. Returns 0 when malformed. */
static int parse_fields(const char *p, struct fields *f) {
    if (!p || *p != '[') return 0;
    p++;
    f->n = 0;
    const char *fs = p;
    while (*p && *p != ']' && f->n < MAX_FIELDS) {
        if (*p == ',') {
            f->start[f->n] = fs;
            f->len[f->n] = (size_t)(p - fs);
            f->n++;
            fs = p + 1;
        }
        p++;
    }
    if (*p != ']') return 0;
    f->start[f->n] = fs;
    f->len[f->n] = (size_t)(p - fs);
    f->n++;
    return 1;
}

static int field_equals(const struct fields *f, int idx, const char *s) {
    if (idx < 0 || idx >= f->n) return 0;
    size_t n = strlen(s);
    return f->len[idx] == n && memcmp(f->start[idx], s, n) == 0;
}

static int field_to_int(const struct fields *f, int idx) {
    if (idx < 0 || idx >= f->n || f->len[idx] == 0 || f->len[idx] > 9) return -1;
    int v = 0;
    for (size_t i = 0; i < f->len[idx]; i++) {
        char c = f->start[idx][i];
        if (c < '0' || c > '9') return -1;
        v = v * 10 + (c - '0');
    }
    return v;
}

/* Writes the line with the field at idx replaced by new_text. The original
 * line terminator is preserved so the reader still sees one event per line. */
static void emit_with_replaced_field(const char *line, size_t body_len,
                                     size_t total_len,
                                     const struct fields *f, int idx,
                                     const char *new_text) {
    size_t head = (size_t)(f->start[idx] - line);
    size_t tail = head + f->len[idx];
    fwrite(line, 1, head, stdout);
    fputs(new_text, stdout);
    if (tail < body_len) fwrite(line + tail, 1, body_len - tail, stdout);
    if (total_len > body_len) fwrite(line + body_len, 1, total_len - body_len, stdout);
    fflush(stdout);
}

static void handle_line(const char *line, size_t body_len, size_t total_len) {
    /* 1. Flyme card dismissal request: am_finish_activity / wm_finish_activity
     *    with reason "clear-task-index" becomes the AOSP "remove-task". */
    const char *tags[2] = { "am_finish_activity: [", "wm_finish_activity: [" };
    for (int t = 0; t < 2; t++) {
        const char *p = strstr(line, tags[t]);
        if (!p) continue;
        struct fields f;
        if (!parse_fields(p + strlen(tags[t]) - 1, &f)) break;
        if (f.n < 5) break;
        if (!field_equals(&f, 4, "clear-task-index")) break;
        int task = field_to_int(&f, 2);
        if (task < 0) break;
        mark_add(task);
        emit_with_replaced_field(line, body_len, total_len, &f, 4, "remove-task");
        return;
    }

    /* 2. Flyme task removal reason "removeTask" of a dismissed card becomes
     *    the AOSP "remove-task". */
    const char *p = strstr(line, "wm_task_removed: [");
    if (p) {
        struct fields f;
        if (parse_fields(p + strlen("wm_task_removed: [") - 1, &f) && f.n >= 2) {
            int task = field_to_int(&f, 0);
            if (task >= 0 && field_equals(&f, 1, "removeTask") && mark_has(task)) {
                emit_with_replaced_field(line, body_len, total_len, &f, 1, "remove-task");
                return;
            }
        }
    }

    fwrite(line, 1, total_len, stdout);
    fflush(stdout);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    int fds[2];
    if (pipe(fds) != 0) { perror("srlogcat: pipe"); return 1; }
    pid_t pid = fork();
    if (pid < 0) { perror("srlogcat: fork"); return 1; }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() == 1) _exit(1);
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(1);
        close(fds[1]);
        char **nargv = calloc((size_t)argc + 2, sizeof(char *));
        if (!nargv) _exit(1);
        nargv[0] = (char *)"/system/bin/logcat";
        for (int i = 1; i < argc; i++) nargv[i] = argv[i];
        nargv[argc] = NULL;
        execv("/system/bin/logcat", nargv);
        _exit(127);
    }
    g_child = pid;
    close(fds[1]);
    FILE *in = fdopen(fds[0], "r");
    if (!in) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); return 1; }
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while (!g_stopping && (n = getline(&line, &cap, in)) > 0) {
        size_t total = (size_t)n;
        size_t body = total;
        while (body > 0 && (line[body - 1] == '\n' || line[body - 1] == '\r')) body--;
        handle_line(line, body, total);
    }
    free(line);
    fclose(in);
    if (g_child > 0) {
        kill(g_child, SIGKILL);
        waitpid(g_child, NULL, 0);
    }
    return 0;
}
