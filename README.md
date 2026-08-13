# ZOIT Docs

This project implements the COMP2017 version of the collaborative Markdown
editor.  It consists of a threaded server, a console client, and a linked-list
document implementation.

## Build and run

```sh
make
./server 100
./client <server-pid> daniel
```

The interval is measured in milliseconds.  Authorised users and their `read`
or `write` roles are loaded from `roles.txt`.  Enter `QUIT` on the server after
all clients disconnect.  The final document is then written to `doc.md`.

## Design answers

1. Each document character is stored in a doubly linked node.  Insertions and
   deletions relink nodes rather than shifting the remainder of one large
   contiguous buffer.  A contiguous buffer is allocated only when a committed
   document must be printed, saved, or initially transmitted.

2. Every staging node records its cursor position in the committed base
   version and whether it was newly inserted.  Commands in one update interval
   therefore continue to address the same base version.  A deletion removes
   only original nodes in its base range, so it does not accidentally remove
   text inserted by an earlier command.  Deleted ranges are also retained until
   commit so later cursor points and ranges can be adjusted as specified.

3. Multiple-client tests should connect at least two writers and one reader,
   submit edits from separate processes within one broadcast interval, and
   confirm that every client reaches the same document and log.  Important
   cases include simultaneous connection signals, disconnect during a
   broadcast, overlapping edits, a read-only edit attempt, and commands that
   arrive immediately before and after an interval boundary.  Repeating these
   tests under AddressSanitizer and ThreadSanitizer helps expose lifetime and
   race errors that a single run may miss.

4. Ordered-list prefixes are normalised during commit.  The implementation
   scans from the start of each line, counts consecutive lines beginning with
   `digit + dot + space`, and resets the count at a non-list line.  Inserting an
   item can therefore use a temporary `1. ` prefix; commit repairs the complete
   contiguous list in one linear pass.

5. `select` or `epoll` could monitor all client FIFOs in one event loop and
   remove the need for a blocking reader thread per connection.  This
   assignment explicitly requires one POSIX thread per client, so the current
   implementation retains that model.  An event-driven version would still
   need careful serialisation of document updates, but not necessarily one
   thread per client.

6. Threads allow FIFO reads for different clients to block independently while
   the main server keeps accepting connections and issuing timed broadcasts.
   This improves responsiveness compared with a single blocking process.
   Non-blocking I/O is particularly useful for the server terminal and signal
   notification pipe, since neither is allowed to delay a broadcast.  Threads
   do add scheduling and locking overhead, so an event loop can be more
   efficient at very high client counts, but the threaded design is simple and
   suitable for this assignment's scale.
