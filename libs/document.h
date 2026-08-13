#ifndef DOCUMENT_H
#define DOCUMENT_H

#include <stddef.h>
#include <stdint.h>

/* A character node.  base_pos is its cursor position in the committed
 * version; inserted nodes are deliberately ignored by later deletions that
 * target that committed version. */
typedef struct chunk {
    char c;
    size_t base_pos;
    int inserted;
    struct chunk *prev;
    struct chunk *next;
} chunk;

typedef struct deleted_range {
    size_t start;
    size_t end;
    struct deleted_range *next;
} deleted_range;

typedef struct {
    uint64_t version;
    chunk *committed_head;
    chunk *committed_tail;
    chunk *staging_head;
    chunk *staging_tail;
    deleted_range *deleted_head;
} document;

#endif
