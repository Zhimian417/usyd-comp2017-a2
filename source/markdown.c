#include "../libs/markdown.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define SUCCESS 0
#define INVALID_CURSOR_POS -1
#define DELETED_POSITION -2
#define OUTDATED_VERSION -3

static void free_chunks(chunk *node) {
    while (node != NULL) {
        chunk *next = node->next;
        free(node);
        node = next;
    }
}

static void free_ranges(deleted_range *range) {
    while (range != NULL) {
        deleted_range *next = range->next;
        free(range);
        range = next;
    }
}

static size_t committed_length(const document *doc) {
    size_t length = 0;
    for (chunk *node = doc->committed_head; node != NULL; node = node->next) {
        length++;
    }
    return length;
}

static int valid_version_and_pos(const document *doc, uint64_t version,
                                 size_t pos) {
    if (doc == NULL || version != doc->version) {
        return OUTDATED_VERSION;
    }
    return pos <= committed_length(doc) ? SUCCESS : INVALID_CURSOR_POS;
}

static int point_deleted(const document *doc, size_t pos) {
    for (deleted_range *r = doc->deleted_head; r != NULL; r = r->next) {
        if (pos > r->start && pos < r->end) {
            return 1;
        }
    }
    return 0;
}

static size_t adjust_point(const document *doc, size_t pos) {
    int changed;
    do {
        changed = 0;
        for (deleted_range *r = doc->deleted_head; r != NULL; r = r->next) {
            if (pos > r->start && pos < r->end) {
                pos = r->start;
                changed = 1;
                break;
            }
        }
    } while (changed);
    return pos;
}

static int adjust_range(const document *doc, size_t *start, size_t *end) {
    int start_deleted = point_deleted(doc, *start);
    int end_deleted = point_deleted(doc, *end);
    if (start_deleted && end_deleted) {
        return DELETED_POSITION;
    }
    for (deleted_range *r = doc->deleted_head; r != NULL; r = r->next) {
        if (start_deleted && *start >= r->start && *start < r->end) {
            size_t to_start = *end >= r->start ? *end - r->start : r->start - *end;
            size_t to_end = *end >= r->end ? *end - r->end : r->end - *end;
            *start = to_start <= to_end ? r->start : r->end;
            start_deleted = point_deleted(doc, *start);
        }
        if (end_deleted && *end >= r->start && *end < r->end) {
            size_t to_start = *start >= r->start ? *start - r->start : r->start - *start;
            size_t to_end = *start >= r->end ? *start - r->end : r->end - *start;
            *end = to_start <= to_end ? r->start : r->end;
            end_deleted = point_deleted(doc, *end);
        }
    }
    return SUCCESS;
}

static int add_deleted_range(document *doc, size_t start, size_t end) {
    deleted_range *range = malloc(sizeof(*range));
    if (range == NULL) {
        return INVALID_CURSOR_POS;
    }
    range->start = start;
    range->end = end;
    range->next = doc->deleted_head;
    doc->deleted_head = range;
    return SUCCESS;
}

/* New text at a boundary is placed before earlier insertions at that same
 * boundary.  This gives the specified "World", then "Hello " at position 0
 * result: "Hello World". */
static chunk *insertion_target(document *doc, size_t base_pos) {
    chunk *node = doc->staging_head;
    while (node != NULL && node->base_pos < base_pos) {
        node = node->next;
    }
    return node;
}

static int insert_raw(document *doc, size_t base_pos, const char *text) {
    chunk *first = NULL;
    chunk *last = NULL;
    for (size_t i = 0; text[i] != '\0'; i++) {
        chunk *node = calloc(1, sizeof(*node));
        if (node == NULL) {
            free_chunks(first);
            return INVALID_CURSOR_POS;
        }
        node->c = text[i];
        node->base_pos = base_pos;
        node->inserted = 1;
        node->prev = last;
        if (last != NULL) {
            last->next = node;
        } else {
            first = node;
        }
        last = node;
    }
    if (first == NULL) {
        return SUCCESS;
    }

    chunk *after = insertion_target(doc, base_pos);
    chunk *before = after == NULL ? doc->staging_tail : after->prev;
    first->prev = before;
    last->next = after;
    if (before != NULL) before->next = first;
    else doc->staging_head = first;
    if (after != NULL) after->prev = last;
    else doc->staging_tail = last;
    return SUCCESS;
}

static char char_before_boundary(const document *doc, size_t pos) {
    char result = '\0';
    for (chunk *node = doc->staging_head; node != NULL; node = node->next) {
        if (node->base_pos >= pos) break;
        result = node->c;
    }
    return result;
}

static char char_at_or_after_boundary(const document *doc, size_t pos) {
    for (chunk *node = doc->staging_head; node != NULL; node = node->next) {
        if (node->base_pos >= pos) return node->c;
    }
    return '\0';
}

static int insert_block_prefix(document *doc, uint64_t version, size_t pos,
                               const char *prefix) {
    char *combined;
    int status = valid_version_and_pos(doc, version, pos);
    if (status != SUCCESS) return status;
    pos = adjust_point(doc, pos);
    if (pos > 0 && char_before_boundary(doc, pos) != '\n') {
        combined = malloc(strlen(prefix) + 2);
        if (combined == NULL) return INVALID_CURSOR_POS;
        combined[0] = '\n';
        strcpy(combined + 1, prefix);
        status = insert_raw(doc, pos, combined);
        free(combined);
        return status;
    }
    return insert_raw(doc, pos, prefix);
}

static int wrap(document *doc, uint64_t version, size_t start, size_t end,
                const char *left, const char *right) {
    size_t length;
    int status;
    if (doc == NULL || version != doc->version) return OUTDATED_VERSION;
    length = committed_length(doc);
    if (start >= end || start > length || end > length) return INVALID_CURSOR_POS;
    status = adjust_range(doc, &start, &end);
    if (status != SUCCESS) return status;
    status = insert_raw(doc, end, right);
    if (status != SUCCESS) return status;
    return insert_raw(doc, start, left);
}

document *markdown_init(void) {
    return calloc(1, sizeof(document));
}

void markdown_free(document *doc) {
    if (doc == NULL) return;
    free_chunks(doc->committed_head);
    free_chunks(doc->staging_head);
    free_ranges(doc->deleted_head);
    free(doc);
}

int markdown_insert(document *doc, uint64_t version, size_t pos,
                    const char *content) {
    int status = valid_version_and_pos(doc, version, pos);
    if (status != SUCCESS) return status;
    if (content == NULL) return INVALID_CURSOR_POS;
    pos = adjust_point(doc, pos);
    return insert_raw(doc, pos, content);
}

int markdown_delete(document *doc, uint64_t version, size_t pos, size_t len) {
    size_t length;
    size_t end;
    int status;
    if (doc == NULL || version != doc->version) return OUTDATED_VERSION;
    length = committed_length(doc);
    if (pos > length || (len > 0 && pos == length)) return INVALID_CURSOR_POS;
    if (len == 0) return SUCCESS;
    end = len > length - pos ? length : pos + len;
    status = adjust_range(doc, &pos, &end);
    if (status != SUCCESS) return status;
    if (pos >= end) return INVALID_CURSOR_POS;

    chunk *node = doc->staging_head;
    while (node != NULL) {
        chunk *next = node->next;
        if (!node->inserted && node->base_pos >= pos && node->base_pos < end) {
            if (node->prev != NULL) node->prev->next = node->next;
            else doc->staging_head = node->next;
            if (node->next != NULL) node->next->prev = node->prev;
            else doc->staging_tail = node->prev;
            free(node);
        }
        node = next;
    }
    status = add_deleted_range(doc, pos, end);
    return status;
}

int markdown_newline(document *doc, uint64_t version, size_t pos) {
    return markdown_insert(doc, version, pos, "\n");
}

int markdown_heading(document *doc, uint64_t version, size_t level, size_t pos) {
    char prefix[5];
    if (level < 1 || level > 3) return INVALID_CURSOR_POS;
    memset(prefix, '#', level);
    prefix[level] = ' ';
    prefix[level + 1] = '\0';
    return insert_block_prefix(doc, version, pos, prefix);
}

int markdown_bold(document *doc, uint64_t version, size_t start, size_t end) {
    return wrap(doc, version, start, end, "**", "**");
}

int markdown_italic(document *doc, uint64_t version, size_t start, size_t end) {
    return wrap(doc, version, start, end, "*", "*");
}

int markdown_blockquote(document *doc, uint64_t version, size_t pos) {
    return insert_block_prefix(doc, version, pos, "> ");
}

int markdown_ordered_list(document *doc, uint64_t version, size_t pos) {
    /* The complete list is normalised after commit, so inserting 1. here is
     * sufficient even when this command splits an existing item. */
    return insert_block_prefix(doc, version, pos, "1. ");
}

int markdown_unordered_list(document *doc, uint64_t version, size_t pos) {
    return insert_block_prefix(doc, version, pos, "- ");
}

int markdown_code(document *doc, uint64_t version, size_t start, size_t end) {
    return wrap(doc, version, start, end, "`", "`");
}

int markdown_horizontal_rule(document *doc, uint64_t version, size_t pos) {
    char text[6];
    size_t used = 0;
    int status = valid_version_and_pos(doc, version, pos);
    if (status != SUCCESS) return status;
    pos = adjust_point(doc, pos);
    if (pos > 0 && char_before_boundary(doc, pos) != '\n') text[used++] = '\n';
    memcpy(text + used, "---", 3);
    used += 3;
    if (char_at_or_after_boundary(doc, pos) != '\n') text[used++] = '\n';
    text[used] = '\0';
    return insert_raw(doc, pos, text);
}

int markdown_link(document *doc, uint64_t version, size_t start, size_t end,
                  const char *url) {
    char *closing;
    int status;
    if (url == NULL) return INVALID_CURSOR_POS;
    closing = malloc(strlen(url) + 4);
    if (closing == NULL) return INVALID_CURSOR_POS;
    (void)snprintf(closing, strlen(url) + 4, "](%s)", url);
    status = wrap(doc, version, start, end, "[", closing);
    free(closing);
    return status;
}

void markdown_print(const document *doc, FILE *stream) {
    char *text = markdown_flatten(doc);
    if (text != NULL) {
        fputs(text, stream);
        free(text);
    }
}

char *markdown_flatten(const document *doc) {
    size_t length = committed_length(doc);
    char *text = malloc(length + 1);
    size_t i = 0;
    if (text == NULL) return NULL;
    for (chunk *node = doc == NULL ? NULL : doc->committed_head;
         node != NULL; node = node->next) {
        text[i++] = node->c;
    }
    text[i] = '\0';
    return text;
}

static void renumber_ordered_lists(chunk *head) {
    int number = 0;
    int line_start = 1;
    for (chunk *node = head; node != NULL; node = node->next) {
        if (line_start && isdigit((unsigned char)node->c) &&
            node->next != NULL && node->next->c == '.' &&
            node->next->next != NULL && node->next->next->c == ' ') {
            number++;
            node->c = (char)('0' + number);
        } else if (line_start) {
            number = 0;
        }
        line_start = node->c == '\n';
    }
}

void markdown_increment_version(document *doc) {
    size_t pos = 0;
    if (doc == NULL) return;
    free_chunks(doc->committed_head);
    doc->committed_head = doc->staging_head;
    doc->committed_tail = doc->staging_tail;
    doc->staging_head = NULL;
    doc->staging_tail = NULL;
    renumber_ordered_lists(doc->committed_head);

    chunk *previous = NULL;
    for (chunk *node = doc->committed_head; node != NULL; node = node->next) {
        node->base_pos = pos++;
        node->inserted = 0;
        previous = node;
    }
    doc->committed_tail = previous;

    for (chunk *node = doc->committed_head; node != NULL; node = node->next) {
        chunk *copy = malloc(sizeof(*copy));
        if (copy == NULL) {
            free_chunks(doc->staging_head);
            doc->staging_head = NULL;
            doc->staging_tail = NULL;
            break;
        }
        *copy = *node;
        copy->prev = doc->staging_tail;
        copy->next = NULL;
        if (doc->staging_tail != NULL) doc->staging_tail->next = copy;
        else doc->staging_head = copy;
        doc->staging_tail = copy;
    }
    free_ranges(doc->deleted_head);
    doc->deleted_head = NULL;
    doc->version++;
}
