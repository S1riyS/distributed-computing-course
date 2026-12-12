#define _POSIX_C_SOURCE 200809L

#include "banking.h"
#include "common.h"
#include "context.h"
#include "pa2345.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int events_fd = -1;
static int use_mutex = 0;

static int done_from[MAX_PROCESS_ID + 1];
static int done_count = 0;

typedef struct {
    local_id id;
    timestamp_t time;
} CsRequest;

static CsRequest queue[MAX_PROCESS_ID + 1];
static int queue_len = 0;
static int reply_from[MAX_PROCESS_ID + 1];

static void log_event(const char *text) {
    fputs(text, stdout);
    fflush(stdout);

    size_t len = strlen(text);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(events_fd, text + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        off += (size_t)n;
    }
}

static void set_message(Message *msg, int type, const void *payload, uint16_t len, timestamp_t time) {
    memset(msg, 0, sizeof(*msg));
    msg->s_header.s_magic = MESSAGE_MAGIC;
    msg->s_header.s_type = (int16_t)type;
    msg->s_header.s_local_time = time;
    msg->s_header.s_payload_len = len;
    if (len > 0 && payload != NULL) memcpy(msg->s_payload, payload, len);
}

static int set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int bind_pipes(Context *ctx, int pipes[][MAX_PROCESS_ID + 1][2]) {
    local_id n = ctx->process_count;
    for (local_id i = 0; i < n; i++) {
        ctx->read_fd[i] = -1;
        ctx->write_fd[i] = -1;
    }
    for (local_id from = 0; from < n; from++) {
        for (local_id to = 0; to < n; to++) {
            if (from == to) continue;
            if (ctx->id == to) ctx->read_fd[from] = pipes[from][to][0];
            else if (close(pipes[from][to][0]) != 0) return -1;
            if (ctx->id == from) ctx->write_fd[to] = pipes[from][to][1];
            else if (close(pipes[from][to][1]) != 0) return -1;
        }
    }
    for (local_id i = 0; i < n; i++) {
        if (i == ctx->id) continue;
        if (set_nonblock(ctx->read_fd[i]) != 0 || set_nonblock(ctx->write_fd[i]) != 0) return -1;
    }
    return 0;
}

static int earlier(CsRequest left, CsRequest right) {
    if (left.time != right.time) return left.time < right.time;
    return left.id < right.id;
}

static int queue_find(local_id id) {
    for (int i = 0; i < queue_len; i++) {
        if (queue[i].id == id) return i;
    }
    return -1;
}

static void queue_put(local_id id, timestamp_t time) {
    int index = queue_find(id);
    if (index < 0) {
        queue[queue_len].id = id;
        queue[queue_len].time = time;
        queue_len++;
        return;
    }
    queue[index].time = time;
}

static void queue_drop(local_id id) {
    int index = queue_find(id);
    if (index < 0) return;
    queue[index] = queue[queue_len - 1];
    queue_len--;
}

static int own_request_first(local_id self) {
    int index = queue_find(self);
    if (index < 0) return 0;
    for (int i = 0; i < queue_len; i++) {
        if (i != index && earlier(queue[i], queue[index])) return 0;
    }
    return 1;
}

static int all_replies(const Context *ctx) {
    for (local_id id = 0; id < ctx->process_count; id++) {
        if (id != ctx->id && !reply_from[id]) return 0;
    }
    return 1;
}

static int handle_message(Context *ctx, const Message *msg) {
    local_id from = ctx->last_from;
    int type = msg->s_header.s_type;

    if (type == CS_REQUEST) {
        queue_put(from, msg->s_header.s_local_time);
        Message reply;
        set_message(&reply, CS_REPLY, NULL, 0, 0);
        return send(ctx, from, &reply);
    }
    if (type == CS_REPLY) {
        reply_from[from] = 1;
        return 0;
    }
    if (type == CS_RELEASE) {
        queue_drop(from);
        return 0;
    }
    if (type == DONE) {
        if (from > 0 && !done_from[from]) {
            done_from[from] = 1;
            done_count++;
        }
        return 0;
    }
    return -1;
}

int request_cs(const void *self) {
    Context *ctx = (Context *)self;
    memset(reply_from, 0, sizeof(reply_from));

    Message msg;
    set_message(&msg, CS_REQUEST, NULL, 0, 0);
    if (send_multicast(ctx, &msg) != 0) return -1;
    queue_put(ctx->id, get_lamport_time());

    while (!own_request_first(ctx->id) || !all_replies(ctx)) {
        if (receive_any(ctx, &msg) != 0) return -1;
        if (handle_message(ctx, &msg) != 0) return -1;
    }
    return 0;
}

int release_cs(const void *self) {
    Context *ctx = (Context *)self;
    queue_drop(ctx->id);

    Message msg;
    set_message(&msg, CS_RELEASE, NULL, 0, 0);
    return send_multicast(ctx, &msg);
}

static int await_started(Context *ctx) {
    for (local_id from = 1; from < ctx->process_count; from++) {
        if (from == ctx->id) continue;
        Message msg;
        if (receive(ctx, from, &msg) != 0 || msg.s_header.s_type != STARTED) return -1;
    }
    return 0;
}

static int collect_done(Context *ctx, int need) {
    while (done_count < need) {
        Message msg;
        if (receive_any(ctx, &msg) != 0) return -1;
        if (handle_message(ctx, &msg) != 0) return -1;
    }
    return 0;
}

static int child_work(Context *ctx) {
    char text[128];
    Message msg;
    timestamp_t now = (timestamp_t)(get_lamport_time() + 1);

    snprintf(text, sizeof(text), log_started_fmt, (int)now, ctx->id, getpid(), getppid(), 0);
    log_event(text);
    set_message(&msg, STARTED, text, (uint16_t)strlen(text), now);
    if (send_multicast(ctx, &msg) != 0) return -1;
    if (await_started(ctx) != 0) return -1;

    now = get_lamport_time();
    snprintf(text, sizeof(text), log_received_all_started_fmt, (int)now, ctx->id);
    log_event(text);

    int total = ctx->id * 5;
    for (int step = 1; step <= total; step++) {
        if (use_mutex && request_cs(ctx) != 0) return -1;
        snprintf(text, sizeof(text), log_loop_operation_fmt, ctx->id, step, total);
        print(text);
        if (use_mutex && release_cs(ctx) != 0) return -1;
    }

    now = (timestamp_t)(get_lamport_time() + 1);
    snprintf(text, sizeof(text), log_done_fmt, (int)now, ctx->id, 0);
    log_event(text);
    set_message(&msg, DONE, text, (uint16_t)strlen(text), now);
    if (send_multicast(ctx, &msg) != 0) return -1;
    if (collect_done(ctx, ctx->process_count - 2) != 0) return -1;

    now = get_lamport_time();
    snprintf(text, sizeof(text), log_received_all_done_fmt, (int)now, ctx->id);
    log_event(text);
    return 0;
}

static int parent_work(Context *ctx) {
    if (await_started(ctx) != 0) return -1;
    if (collect_done(ctx, ctx->process_count - 1) != 0) return -1;

    for (local_id i = 1; i < ctx->process_count; i++) {
        int status = 0;
        if (wait(&status) < 0) return -1;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return -1;
    }
    return 0;
}

void transfer(void *parent_data, local_id src, local_id dst, balance_t amount) {
}

static int read_args(int argc, char *argv[]) {
    int child_count = -1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mutexl") == 0) {
            use_mutex = 1;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            child_count = atoi(argv[++i]);
        } else {
            return -1;
        }
    }
    if (child_count < 0 || child_count >= MAX_PROCESS_ID) return -1;
    return child_count;
}

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    int child_count = read_args(argc, argv);
    if (child_count < 0) return 1;

    local_id process_count = (local_id)(child_count + 1);
    int pipes[MAX_PROCESS_ID + 1][MAX_PROCESS_ID + 1][2];

    FILE *pipes_file = fopen(pipes_log, "w");
    if (pipes_file == NULL) return 1;
    for (local_id from = 0; from < process_count; from++) {
        for (local_id to = 0; to < process_count; to++) {
            if (from == to) continue;
            if (pipe(pipes[from][to]) != 0) return 1;
            if (set_nonblock(pipes[from][to][0]) != 0 || set_nonblock(pipes[from][to][1]) != 0) return 1;
            fprintf(pipes_file, "%d -> %d read=%d write=%d\n", (int)from, (int)to, pipes[from][to][0],
                    pipes[from][to][1]);
        }
    }
    if (fclose(pipes_file) != 0) return 1;

    events_fd = open(events_log, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (events_fd < 0) return 1;

    local_id id = PARENT_ID;
    for (local_id i = 1; i < process_count; i++) {
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid == 0) {
            id = i;
            break;
        }
    }

    Context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.id = id;
    ctx.process_count = process_count;
    if (bind_pipes(&ctx, pipes) != 0) return 1;

    int rc = (id == PARENT_ID) ? parent_work(&ctx) : child_work(&ctx);
    return rc == 0 ? 0 : 1;
}
