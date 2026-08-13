#define _POSIX_C_SOURCE 200809L
#include "../libs/markdown.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef SIGRTMIN
#define SIGRTMIN SIGUSR1
#endif

#define MAX_USERNAME 64
#define MAX_COMMAND_BYTES 256

typedef struct role {
    char username[MAX_USERNAME];
    char permission;
} role;

typedef struct client {
    pid_t pid;
    pthread_t thread;
    char username[MAX_USERNAME];
    char permission;
    int from_client;
    int to_client;
    int active;
    struct client *next;
} client;

typedef struct command {
    char *text;
    char username[MAX_USERNAME];
    char permission;
    uint64_t version;
    struct command *next;
} command;

static document *shared_doc;
static role *roles;
static size_t role_count;
static client *clients;
static command *commands_head;
static command *commands_tail;
static char *log_text;
static size_t log_length;
static pthread_mutex_t document_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t commands_lock = PTHREAD_MUTEX_INITIALIZER;
static int signal_pipe[2] = {-1, -1};

static void connection_signal(int number, siginfo_t *info, void *context) {
    pid_t pid = info->si_pid;
    (void)number;
    (void)context;
    if (signal_pipe[1] >= 0) (void)write(signal_pipe[1], &pid, sizeof(pid));
}

static void fifo_names(pid_t pid, char *c2s, size_t c2s_size,
                       char *s2c, size_t s2c_size) {
    snprintf(c2s, c2s_size, "FIFO_C2S_%ld", (long)pid);
    snprintf(s2c, s2c_size, "FIFO_S2C_%ld", (long)pid);
}

static void close_client(client *item) {
    char c2s[64], s2c[64];
    if (item->from_client >= 0) close(item->from_client);
    if (item->to_client >= 0) close(item->to_client);
    item->from_client = -1;
    item->to_client = -1;
    fifo_names(item->pid, c2s, sizeof(c2s), s2c, sizeof(s2c));
    unlink(c2s);
    unlink(s2c);
}

static char lookup_permission(const char *username) {
    for (size_t i = 0; i < role_count; i++) {
        if (strcmp(roles[i].username, username) == 0) return roles[i].permission;
    }
    return 0;
}

static int write_all(int fd, const void *data, size_t size) {
    const char *bytes = data;
    while (size > 0) {
        ssize_t written = write(fd, bytes, size);
        if (written < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        bytes += (size_t)written;
        size -= (size_t)written;
    }
    return 0;
}

static void append_log(const char *text) {
    size_t added = strlen(text);
    char *grown = realloc(log_text, log_length + added + 1);
    if (grown == NULL) return;
    log_text = grown;
    memcpy(log_text + log_length, text, added + 1);
    log_length += added;
}

static void enqueue_command(client *owner, const char *text) {
    command *item = calloc(1, sizeof(*item));
    if (item == NULL) return;
    item->text = strdup(text);
    if (item->text == NULL) {
        free(item);
        return;
    }
    snprintf(item->username, sizeof(item->username), "%s", owner->username);
    item->permission = owner->permission;
    pthread_mutex_lock(&document_lock);
    item->version = shared_doc->version;
    pthread_mutex_unlock(&document_lock);

    pthread_mutex_lock(&commands_lock);
    if (commands_tail != NULL) commands_tail->next = item;
    else commands_head = item;
    commands_tail = item;
    pthread_mutex_unlock(&commands_lock);
}

static void deactivate_client(client *item) {
    pthread_mutex_lock(&clients_lock);
    item->active = 0;
    pthread_mutex_unlock(&clients_lock);
}

static void *client_worker(void *argument) {
    client *item = argument;
    char c2s[64], s2c[64];
    char username[MAX_USERNAME];
    FILE *input = NULL;
    FILE *output = NULL;

    fifo_names(item->pid, c2s, sizeof(c2s), s2c, sizeof(s2c));
    unlink(c2s);
    unlink(s2c);
    if (mkfifo(c2s, 0600) != 0 || mkfifo(s2c, 0600) != 0) goto done;
    if (kill(item->pid, SIGRTMIN + 1) != 0) goto done;

    item->from_client = open(c2s, O_RDONLY);
    if (item->from_client < 0) goto done;
    item->to_client = open(s2c, O_WRONLY);
    if (item->to_client < 0) goto done;
    input = fdopen(item->from_client, "r");
    output = fdopen(item->to_client, "w");
    if (input == NULL || output == NULL) goto done;

    if (fgets(username, sizeof(username), input) == NULL) goto done;
    username[strcspn(username, "\r\n")] = '\0';
    item->permission = lookup_permission(username);
    snprintf(item->username, sizeof(item->username), "%s", username);
    if (item->permission == 0) {
        fputs("Reject UNAUTHORISED\n", output);
        fflush(output);
        sleep(1);
        goto done;
    }

    pthread_mutex_lock(&document_lock);
    char *contents = markdown_flatten(shared_doc);
    uint64_t version = shared_doc->version;
    pthread_mutex_unlock(&document_lock);
    if (contents == NULL) goto done;
    fprintf(output, "%s\n%llu\n%zu\n",
            item->permission == 'w' ? "write" : "read",
            (unsigned long long)version, strlen(contents));
    fwrite(contents, 1, strlen(contents), output);
    fflush(output);
    free(contents);

    pthread_mutex_lock(&clients_lock);
    item->active = 1;
    pthread_mutex_unlock(&clients_lock);

    char line[MAX_COMMAND_BYTES + 2];
    while (fgets(line, sizeof(line), input) != NULL) {
        size_t length = strlen(line);
        if (length == 0 || line[length - 1] != '\n') {
            int ch;
            while ((ch = fgetc(input)) != '\n' && ch != EOF) {}
            continue;
        }
        if (length > MAX_COMMAND_BYTES) continue;
        line[--length] = '\0';
        if (length > 0 && line[length - 1] == '\r') continue;
        int printable = 1;
        for (size_t i = 0; i < length; i++) {
            if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) {
                printable = 0;
                break;
            }
        }
        if (!printable) continue;
        if (strcmp(line, "DISCONNECT") == 0) break;
        enqueue_command(item, line);
    }

done:
    deactivate_client(item);
    if (input != NULL) fclose(input);
    else if (item->from_client >= 0) close(item->from_client);
    if (output != NULL) fclose(output);
    else if (item->to_client >= 0) close(item->to_client);
    item->from_client = -1;
    item->to_client = -1;
    char f1[64], f2[64];
    fifo_names(item->pid, f1, sizeof(f1), f2, sizeof(f2));
    unlink(f1);
    unlink(f2);
    return NULL;
}

static int parse_size(const char *text, size_t *value) {
    char *end;
    unsigned long long parsed;
    if (text == NULL || *text == '\0' || *text == '-') return -1;
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno != 0 || *end != '\0' || parsed > SIZE_MAX) return -1;
    *value = (size_t)parsed;
    return 0;
}

static int execute(const char *text, uint64_t version) {
    char copy[MAX_COMMAND_BYTES + 1];
    char *save = NULL;
    char *name;
    char *a;
    char *b;
    char *extra;
    size_t x, y;
    snprintf(copy, sizeof(copy), "%s", text);
    name = strtok_r(copy, " ", &save);
    if (name == NULL) return -1;
    a = strtok_r(NULL, " ", &save);

    if (strcmp(name, "INSERT") == 0) {
        char *content = save;
        if (parse_size(a, &x) || content == NULL || *content == '\0') return -1;
        return markdown_insert(shared_doc, version, x, content);
    }
    if (strcmp(name, "DEL") == 0) {
        b = strtok_r(NULL, " ", &save);
        extra = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y) || extra != NULL) return -1;
        return markdown_delete(shared_doc, version, x, y);
    }
    if (strcmp(name, "HEADING") == 0) {
        b = strtok_r(NULL, " ", &save);
        extra = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y) || extra != NULL) return -1;
        return markdown_heading(shared_doc, version, x, y);
    }
    if (strcmp(name, "BOLD") == 0 || strcmp(name, "ITALIC") == 0 ||
        strcmp(name, "CODE") == 0) {
        b = strtok_r(NULL, " ", &save);
        extra = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y) || extra != NULL) return -1;
        if (strcmp(name, "BOLD") == 0) return markdown_bold(shared_doc, version, x, y);
        if (strcmp(name, "ITALIC") == 0) return markdown_italic(shared_doc, version, x, y);
        return markdown_code(shared_doc, version, x, y);
    }
    if (strcmp(name, "LINK") == 0) {
        b = strtok_r(NULL, " ", &save);
        char *url = strtok_r(NULL, " ", &save);
        extra = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y) || url == NULL || extra != NULL) return -1;
        return markdown_link(shared_doc, version, x, y, url);
    }
    extra = strtok_r(NULL, " ", &save);
    if (a == NULL || extra != NULL || parse_size(a, &x)) return -1;
    if (strcmp(name, "NEWLINE") == 0) return markdown_newline(shared_doc, version, x);
    if (strcmp(name, "BLOCKQUOTE") == 0) return markdown_blockquote(shared_doc, version, x);
    if (strcmp(name, "ORDERED_LIST") == 0) return markdown_ordered_list(shared_doc, version, x);
    if (strcmp(name, "UNORDERED_LIST") == 0) return markdown_unordered_list(shared_doc, version, x);
    if (strcmp(name, "HORIZONTAL_RULE") == 0) return markdown_horizontal_rule(shared_doc, version, x);
    return -1;
}

static int is_edit(const char *text) {
    static const char *names[] = {"INSERT", "DEL", "NEWLINE", "HEADING", "BOLD",
        "ITALIC", "BLOCKQUOTE", "ORDERED_LIST", "UNORDERED_LIST", "CODE",
        "HORIZONTAL_RULE", "LINK"};
    size_t first = strcspn(text, " ");
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i]) == first && strncmp(text, names[i], first) == 0) return 1;
    }
    return 0;
}

static const char *reason_for(int result) {
    if (result == -2) return "DELETED_POSITION";
    if (result == -3) return "OUTDATED_VERSION";
    return "INVALID_POSITION";
}

static void broadcast_interval(void) {
    command *list;
    int changed = 0;
    uint64_t old_version;
    char *body = strdup("");
    size_t body_length = 0;

    pthread_mutex_lock(&commands_lock);
    list = commands_head;
    commands_head = commands_tail = NULL;
    pthread_mutex_unlock(&commands_lock);

    pthread_mutex_lock(&document_lock);
    old_version = shared_doc->version;
    for (command *item = list; item != NULL; item = item->next) {
        int result;
        if (!is_edit(item->text)) result = -1;
        else if (item->permission != 'w') result = -4;
        else result = execute(item->text, item->version);
        if (result == 0) changed = 1;

        const char *status = result == 0 ? "SUCCESS" :
            (result == -4 ? "Reject UNAUTHORISED" : NULL);
        char line[512];
        if (status != NULL) {
            snprintf(line, sizeof(line), "EDIT %s %s %s\n",
                     item->username, item->text, status);
        } else {
            snprintf(line, sizeof(line), "EDIT %s %s Reject %s\n",
                     item->username, item->text, reason_for(result));
        }
        size_t n = strlen(line);
        char *grown = realloc(body, body_length + n + 1);
        if (grown != NULL) {
            body = grown;
            memcpy(body + body_length, line, n + 1);
            body_length += n;
        }
    }
    if (changed) markdown_increment_version(shared_doc);
    uint64_t sent_version = shared_doc->version;
    pthread_mutex_unlock(&document_lock);

    char header[64];
    snprintf(header, sizeof(header), "VERSION %llu\n", (unsigned long long)sent_version);
    size_t total = strlen(header) + body_length + 5;
    char *message = malloc(total);
    if (message != NULL) {
        snprintf(message, total, "%s%sEND\n", header, body == NULL ? "" : body);
        if (list != NULL) append_log(message);
        pthread_mutex_lock(&clients_lock);
        for (client *item = clients; item != NULL; item = item->next) {
            if (item->active && item->to_client >= 0 &&
                write_all(item->to_client, message, strlen(message)) != 0) {
                item->active = 0;
            }
        }
        pthread_mutex_unlock(&clients_lock);
        free(message);
    }
    free(body);
    while (list != NULL) {
        command *next = list->next;
        free(list->text);
        free(list);
        list = next;
    }
    (void)old_version;
}

static int load_roles(void) {
    FILE *file = fopen("roles.txt", "r");
    char line[256], username[MAX_USERNAME], permission[16];
    if (file == NULL) return -1;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (sscanf(line, " %63s %15s", username, permission) != 2) continue;
        char value = strcmp(permission, "write") == 0 ? 'w' :
                     strcmp(permission, "read") == 0 ? 'r' : 0;
        if (value == 0) continue;
        role *grown = realloc(roles, (role_count + 1) * sizeof(*roles));
        if (grown == NULL) { fclose(file); return -1; }
        roles = grown;
        snprintf(roles[role_count].username, MAX_USERNAME, "%s", username);
        roles[role_count++].permission = value;
    }
    fclose(file);
    return 0;
}

static int connected_clients(void) {
    int count = 0;
    pthread_mutex_lock(&clients_lock);
    for (client *item = clients; item != NULL; item = item->next) count += item->active;
    pthread_mutex_unlock(&clients_lock);
    return count;
}

static void server_debug(const char *line) {
    if (strcmp(line, "DOC?") == 0) {
        pthread_mutex_lock(&document_lock);
        puts("DOC?");
        markdown_print(shared_doc, stdout);
        putchar('\n');
        pthread_mutex_unlock(&document_lock);
    } else if (strcmp(line, "LOG?") == 0) {
        puts("LOG?");
        if (log_text != NULL) fputs(log_text, stdout);
    }
    fflush(stdout);
}

int main(int argc, char **argv) {
    char *end;
    unsigned long interval;
    struct sigaction action;
    struct timespec last, now;
    int running = 1;
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <TIME_INTERVAL_ms>\n", argv[0]);
        return EXIT_FAILURE;
    }
    interval = strtoul(argv[1], &end, 10);
    if (*argv[1] == '\0' || *end != '\0' || interval == 0) return EXIT_FAILURE;
    if (load_roles() != 0 || (shared_doc = markdown_init()) == NULL) return EXIT_FAILURE;

    if (pipe(signal_pipe) != 0) return EXIT_FAILURE;
    fcntl(signal_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(signal_pipe[1], F_SETFL, O_NONBLOCK);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = connection_signal;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGRTMIN, &action, NULL) != 0) return EXIT_FAILURE;
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    printf("Server PID: %ld\n", (long)getpid());
    fflush(stdout);
    clock_gettime(CLOCK_MONOTONIC, &last);

    while (running) {
        pid_t connecting_pid;
        while (read(signal_pipe[0], &connecting_pid, sizeof(connecting_pid)) ==
               (ssize_t)sizeof(connecting_pid)) {
            int already_known = 0;
            pthread_mutex_lock(&clients_lock);
            for (client *known = clients; known != NULL; known = known->next) {
                if (known->pid == connecting_pid) {
                    already_known = 1;
                    break;
                }
            }
            pthread_mutex_unlock(&clients_lock);
            if (already_known) continue;
            client *item = calloc(1, sizeof(*item));
            if (item != NULL) {
                item->pid = connecting_pid;
                item->from_client = item->to_client = -1;
                pthread_mutex_lock(&clients_lock);
                item->next = clients;
                clients = item;
                pthread_mutex_unlock(&clients_lock);
                if (pthread_create(&item->thread, NULL, client_worker, item) != 0) {
                    pthread_mutex_lock(&clients_lock);
                    if (clients == item) clients = item->next;
                    pthread_mutex_unlock(&clients_lock);
                    free(item);
                }
            }
        }

        char input[64];
        ssize_t n = read(STDIN_FILENO, input, sizeof(input) - 1);
        if (n > 0) {
            input[n] = '\0';
            input[strcspn(input, "\r\n")] = '\0';
            if (strcmp(input, "QUIT") == 0) {
                int count = connected_clients();
                if (count == 0) running = 0;
                else printf("QUIT rejected, %d clients still connected.\n", count);
            } else server_debug(input);
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t elapsed = (int64_t)(now.tv_sec - last.tv_sec) * 1000;
        elapsed += (int64_t)(now.tv_nsec - last.tv_nsec) / 1000000;
        if (elapsed >= (int64_t)interval) {
            broadcast_interval();
            last = now;
        }
        struct timespec pause_time = {0, 1000000L};
        nanosleep(&pause_time, NULL);
    }

    pthread_mutex_lock(&document_lock);
    char *final = markdown_flatten(shared_doc);
    pthread_mutex_unlock(&document_lock);
    FILE *saved = fopen("doc.md", "w");
    if (saved != NULL && final != NULL) { fputs(final, saved); fclose(saved); }
    free(final);
    while (clients != NULL) {
        client *next = clients->next;
        pthread_join(clients->thread, NULL);
        close_client(clients);
        free(clients);
        clients = next;
    }
    markdown_free(shared_doc);
    free(roles);
    free(log_text);
    close(signal_pipe[0]);
    close(signal_pipe[1]);
    return EXIT_SUCCESS;
}
