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
#include <unistd.h>

#ifndef SIGRTMIN
#define SIGRTMIN SIGUSR1
#endif

#define MAX_COMMAND_BYTES 256

#ifdef __APPLE__
static volatile sig_atomic_t response_received;

static void response_handler(int number) {
    (void)number;
    response_received = 1;
}
#endif

typedef struct state {
    document *doc;
    char role[6];
    char *log;
    size_t log_length;
    FILE *input;
    pthread_mutex_t lock;
} state;

static int read_line(FILE *file, char *buffer, size_t size) {
    if (fgets(buffer, size, file) == NULL) return -1;
    size_t length = strlen(buffer);
    if (length == 0 || buffer[length - 1] != '\n') return -1;
    buffer[length - 1] = '\0';
    return 0;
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

static int apply_edit(document *doc, const char *text) {
    char copy[MAX_COMMAND_BYTES + 1];
    char *save = NULL, *name, *a, *b;
    size_t x, y;
    uint64_t version = doc->version;
    snprintf(copy, sizeof(copy), "%s", text);
    name = strtok_r(copy, " ", &save);
    a = strtok_r(NULL, " ", &save);
    if (name == NULL) return -1;
    if (strcmp(name, "INSERT") == 0) {
        if (parse_size(a, &x) || save == NULL) return -1;
        return markdown_insert(doc, version, x, save);
    }
    if (strcmp(name, "DEL") == 0) {
        b = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y)) return -1;
        return markdown_delete(doc, version, x, y);
    }
    if (strcmp(name, "HEADING") == 0) {
        b = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y)) return -1;
        return markdown_heading(doc, version, x, y);
    }
    if (strcmp(name, "BOLD") == 0 || strcmp(name, "ITALIC") == 0 ||
        strcmp(name, "CODE") == 0) {
        b = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y)) return -1;
        if (strcmp(name, "BOLD") == 0) return markdown_bold(doc, version, x, y);
        if (strcmp(name, "ITALIC") == 0) return markdown_italic(doc, version, x, y);
        return markdown_code(doc, version, x, y);
    }
    if (strcmp(name, "LINK") == 0) {
        b = strtok_r(NULL, " ", &save);
        char *url = strtok_r(NULL, " ", &save);
        if (parse_size(a, &x) || parse_size(b, &y) || url == NULL) return -1;
        return markdown_link(doc, version, x, y, url);
    }
    if (parse_size(a, &x)) return -1;
    if (strcmp(name, "NEWLINE") == 0) return markdown_newline(doc, version, x);
    if (strcmp(name, "BLOCKQUOTE") == 0) return markdown_blockquote(doc, version, x);
    if (strcmp(name, "ORDERED_LIST") == 0) return markdown_ordered_list(doc, version, x);
    if (strcmp(name, "UNORDERED_LIST") == 0) return markdown_unordered_list(doc, version, x);
    if (strcmp(name, "HORIZONTAL_RULE") == 0) return markdown_horizontal_rule(doc, version, x);
    return -1;
}

static void append_log(state *client, const char *line) {
    size_t added = strlen(line);
    char *grown = realloc(client->log, client->log_length + added + 2);
    if (grown == NULL) return;
    client->log = grown;
    memcpy(client->log + client->log_length, line, added);
    client->log_length += added;
    client->log[client->log_length++] = '\n';
    client->log[client->log_length] = '\0';
}

static void *receive_updates(void *argument) {
    state *client = argument;
    char line[512];
    char version_line[64] = "";
    uint64_t announced = 0;
    int successful_edit = 0;
    int logged_block = 0;
    while (read_line(client->input, line, sizeof(line)) == 0) {
        pthread_mutex_lock(&client->lock);
        unsigned long long parsed_version;
        if (sscanf(line, "VERSION %llu", &parsed_version) == 1) {
            announced = (uint64_t)parsed_version;
            successful_edit = 0;
            logged_block = 0;
            snprintf(version_line, sizeof(version_line), "VERSION %llu",
                     parsed_version);
        } else if (strncmp(line, "EDIT ", 5) == 0) {
            if (!logged_block) {
                append_log(client, version_line);
                logged_block = 1;
            }
            append_log(client, line);
            size_t length = strlen(line);
            const char suffix[] = " SUCCESS";
            if (length > sizeof(suffix) - 1 &&
                strcmp(line + length - (sizeof(suffix) - 1), suffix) == 0) {
                char *command = strchr(line + 5, ' ');
                if (command != NULL) {
                    command++;
                    line[length - (sizeof(suffix) - 1)] = '\0';
                    if (apply_edit(client->doc, command) == 0) successful_edit = 1;
                }
            }
        } else if (strcmp(line, "END") == 0) {
            if (logged_block) append_log(client, line);
            if (announced > client->doc->version && successful_edit) {
                markdown_increment_version(client->doc);
            }
        }
        pthread_mutex_unlock(&client->lock);
    }
    return NULL;
}

static int valid_outgoing(const char *line) {
    size_t length = strlen(line);
    if (length + 1 > MAX_COMMAND_BYTES || length == 0) return 0;
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    char *end;
    long server_value;
    pid_t server_pid;
#ifndef __APPLE__
    sigset_t response_signal;
#endif
    char c2s[64], s2c[64], line[512];
    int write_fd = -1, read_fd = -1;
    FILE *output = NULL, *input = NULL;
    pthread_t reader;
    state client = {0};

    if (argc != 3) {
        fprintf(stderr, "Usage: %s <server_pid> <username>\n", argv[0]);
        return EXIT_FAILURE;
    }
    server_value = strtol(argv[1], &end, 10);
    if (*argv[1] == '\0' || *end != '\0' || server_value <= 0) return EXIT_FAILURE;
    server_pid = (pid_t)server_value;

#ifdef __APPLE__
    struct sigaction response_action;
    memset(&response_action, 0, sizeof(response_action));
    response_action.sa_handler = response_handler;
    sigemptyset(&response_action.sa_mask);
    if (sigaction(SIGRTMIN + 1, &response_action, NULL) != 0) return EXIT_FAILURE;
    for (int attempt = 0; attempt < 20 && !response_received; attempt++) {
        if (kill(server_pid, SIGRTMIN) != 0) { perror("kill"); return EXIT_FAILURE; }
        long retry_ns = 30000000L + ((long)getpid() % 70L) * 1000000L;
        struct timespec retry = {0, retry_ns};
        nanosleep(&retry, NULL);
    }
    if (!response_received) return EXIT_FAILURE;
#else
    sigemptyset(&response_signal);
    sigaddset(&response_signal, SIGRTMIN + 1);
    pthread_sigmask(SIG_BLOCK, &response_signal, NULL);
    if (kill(server_pid, SIGRTMIN) != 0) { perror("kill"); return EXIT_FAILURE; }
    int received;
    if (sigwait(&response_signal, &received) != 0) return EXIT_FAILURE;
#endif

    snprintf(c2s, sizeof(c2s), "FIFO_C2S_%ld", (long)getpid());
    snprintf(s2c, sizeof(s2c), "FIFO_S2C_%ld", (long)getpid());
    write_fd = open(c2s, O_WRONLY);
    read_fd = open(s2c, O_RDONLY);
    if (write_fd < 0 || read_fd < 0) { perror("open FIFO"); return EXIT_FAILURE; }
    output = fdopen(write_fd, "w");
    input = fdopen(read_fd, "r");
    if (output == NULL || input == NULL) return EXIT_FAILURE;
    fprintf(output, "%s\n", argv[2]);
    fflush(output);

    if (read_line(input, line, sizeof(line)) != 0) return EXIT_FAILURE;
    if (strncmp(line, "Reject ", 7) == 0) {
        puts(line);
        fclose(output);
        fclose(input);
        return EXIT_FAILURE;
    }
    if (strcmp(line, "write") != 0 && strcmp(line, "read") != 0) return EXIT_FAILURE;
    strcpy(client.role, line);

    if (read_line(input, line, sizeof(line)) != 0) return EXIT_FAILURE;
    uint64_t initial_version;
    unsigned long long parsed_version;
    char trailing;
    if (sscanf(line, "%llu%c", &parsed_version, &trailing) != 1)
        return EXIT_FAILURE;
    initial_version = (uint64_t)parsed_version;
    if (read_line(input, line, sizeof(line)) != 0) return EXIT_FAILURE;
    size_t document_length;
    if (parse_size(line, &document_length) != 0) return EXIT_FAILURE;
    char *contents = malloc(document_length + 1);
    if (contents == NULL) return EXIT_FAILURE;
    if (fread(contents, 1, document_length, input) != document_length) return EXIT_FAILURE;
    contents[document_length] = '\0';
    client.doc = markdown_init();
    if (client.doc == NULL || markdown_insert(client.doc, 0, 0, contents) != 0) return EXIT_FAILURE;
    markdown_increment_version(client.doc);
    client.doc->version = initial_version;
    free(contents);
    client.input = input;
    pthread_mutex_init(&client.lock, NULL);
    if (pthread_create(&reader, NULL, receive_updates, &client) != 0) return EXIT_FAILURE;

    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t length = strlen(line);
        if (length == 0 || line[length - 1] != '\n') {
            int ch; while ((ch = getchar()) != '\n' && ch != EOF) {}
            continue;
        }
        line[--length] = '\0';
        if (length > 0 && line[length - 1] == '\r') line[--length] = '\0';
        if (strcmp(line, "DOC?") == 0) {
            pthread_mutex_lock(&client.lock);
            puts("DOC?");
            markdown_print(client.doc, stdout);
            putchar('\n');
            pthread_mutex_unlock(&client.lock);
        } else if (strcmp(line, "PERM?") == 0) {
            printf("PERM?\n%s\n", client.role);
        } else if (strcmp(line, "LOG?") == 0) {
            pthread_mutex_lock(&client.lock);
            puts("LOG?");
            if (client.log != NULL) fputs(client.log, stdout);
            pthread_mutex_unlock(&client.lock);
        } else if (valid_outgoing(line)) {
            fprintf(output, "%s\n", line);
            fflush(output);
            if (strcmp(line, "DISCONNECT") == 0) break;
        }
        fflush(stdout);
    }
    if (!feof(stdin)) fflush(output);
    fclose(output);
    pthread_join(reader, NULL);
    fclose(input);
    pthread_mutex_destroy(&client.lock);
    markdown_free(client.doc);
    free(client.log);
    return EXIT_SUCCESS;
}
