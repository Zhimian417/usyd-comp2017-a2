# Collaborative Markdown Document Editor

A concurrent client-server document editing system implemented in C using POSIX threads, UNIX signals, and named pipes (FIFOs).

Originally developed as part of **COMP2017 Systems Programming** at the University of Sydney.

## Overview

This project implements a simulated collaborative Markdown document editor in C. A central server maintains the authoritative version of a document, while multiple clients can connect to the server to view and modify the document concurrently.

The system demonstrates core systems programming concepts including inter-process communication (IPC), concurrency, process signalling, dynamic memory management, and client-server synchronisation.

Clients communicate with the server using POSIX named pipes (FIFOs), while UNIX real-time signals are used during the initial connection process. Each connected client is handled by a dedicated POSIX thread on the server.

## Features

- Multi-client collaborative document editing
- Client-server architecture
- Inter-process communication using named pipes (FIFOs)
- POSIX thread-based concurrent client handling
- UNIX real-time signal-based connection handshake
- Role-based access control with `read` and `write` permissions
- Dynamic document storage
- Version-based document synchronisation
- Concurrent command processing
- Markdown-style text formatting
- Document update broadcasting
- Command logging and document inspection
- Graceful client disconnection and server shutdown

## Architecture

The application follows a centralised client-server architecture:

```text
                    ┌─────────────────────┐
                    │       Server        │
                    │                     │
                    │ Authoritative       │
                    │ Document State      │
                    └──────────┬──────────┘
                               │
              ┌────────────────┼────────────────┐
              │                │                │
             FIFO             FIFO             FIFO
              │                │                │
        ┌─────▼─────┐    ┌─────▼─────┐    ┌─────▼─────┐
        │ Client 1  │    │ Client 2  │    │ Client 3  │
        └───────────┘    └───────────┘    └───────────┘
```

The server maintains the canonical document state and coordinates edits submitted by connected clients.

Each client is handled by a dedicated POSIX thread. Two named pipes are created for each connection:

```text
FIFO_C2S_<client_pid>    Client → Server
FIFO_S2C_<client_pid>    Server → Client
```

This provides bidirectional communication between the server and each client.

## How It Works

### 1. Server Startup

The server is started with a document update interval:

```bash
./server <TIME_INTERVAL>
```

For example:

```bash
./server 1000
```

The server starts and prints its process ID:

```text
Server PID: 12345
```

### 2. Client Connection

A client connects using the server PID and a username:

```bash
./client <server_pid> <username>
```

For example:

```bash
./client 12345 alice
```

The client sends a real-time signal (`SIGRTMIN`) to the server to request a connection.

The server then creates a dedicated thread and two FIFOs for the client before responding with `SIGRTMIN+1`.

### 3. Authentication and Permissions

User permissions are configured through `roles.txt`.

Example:

```text
alice write
bob read
charlie write
```

Two permission levels are supported:

- `write` — allows the user to view and modify the document.
- `read` — allows the user to view the document but prevents editing operations.

Unauthorised users are rejected by the server.

### 4. Document Editing

Clients submit editing commands to the server.

The server validates the commands, applies valid edits to the authoritative document state, and records the results.

### 5. Synchronisation

Both the server and connected clients maintain a local representation of the document.

The server periodically processes submitted edits and issues updated document versions. Changes are broadcast to connected clients so that their local document states remain synchronised with the server.

Document versions begin at version `0` and increment when edits are committed.

## Supported Commands

### Text Editing

Insert text at a specified position:

```text
INSERT <pos> <content>
```

Delete characters starting from a specified position:

```text
DEL <pos> <no_char>
```

Insert a newline:

```text
NEWLINE <pos>
```

### Markdown Formatting

Headings:

```text
HEADING <level> <pos>
```

Bold:

```text
BOLD <pos_start> <pos_end>
```

Italic:

```text
ITALIC <pos_start> <pos_end>
```

Blockquote:

```text
BLOCKQUOTE <pos>
```

Ordered list:

```text
ORDERED_LIST <pos>
```

Unordered list:

```text
UNORDERED_LIST <pos>
```

Inline code:

```text
CODE <pos_start> <pos_end>
```

Horizontal rule:

```text
HORIZONTAL_RULE <pos>
```

Hyperlink:

```text
LINK <pos_start> <pos_end> <link>
```

The editor supports Markdown-style formatting including:

```markdown
# Heading 1
## Heading 2
### Heading 3

**bold text**

*italic text*

> blockquote

1. Ordered item
2. Ordered item

- Unordered item

`inline code`

---

[link](https://example.com)
```

### Client Utility Commands

Display the current document:

```text
DOC?
```

Display the client's permission level:

```text
PERM?
```

Display the command log:

```text
LOG?
```

Disconnect from the server:

```text
DISCONNECT
```

### Server Utility Commands

Display the current document:

```text
DOC?
```

Display the command log:

```text
LOG?
```

Shut down the server when no clients are connected:

```text
QUIT
```

## Document Versioning

The editor uses a versioning system to coordinate concurrent modifications.

Clients submit commands based on the document version currently visible to them. The server processes queued edits and periodically publishes a new document version.

A typical broadcast follows the format:

```text
VERSION <version_number>
EDIT <user> <command> SUCCESS
EDIT <user> <command> Reject <reason>
END
```

This allows connected clients to update their local copies of the document and remain synchronised with the authoritative server state.

## Command Validation

Commands may be rejected when they cannot be safely applied.

Possible rejection reasons include:

```text
UNAUTHORISED
INVALID_POSITION
DELETED_POSITION
OUTDATED_VERSION
```

These checks help protect the consistency of the shared document when multiple clients are editing concurrently.

## Concurrency

The server supports multiple connected clients using POSIX threads.

Each client connection is managed by a dedicated server thread. Client commands are queued and processed by the server according to their arrival order during each document update interval.

This design allows multiple users to interact with the server concurrently while maintaining a consistent authoritative document state.

## Building the Project

Compile the project using the provided Makefile:

```bash
make
```

The project is written entirely in C and targets a POSIX-compatible environment.

The implementation uses only standard C and POSIX functionality without external third-party libraries.

## Running the Project

### Start the server

```bash
./server 1000
```

Example output:

```text
Server PID: 12345
```

### Start a client

Open another terminal and run:

```bash
./client 12345 alice
```

Additional clients can be started from separate terminals:

```bash
./client 12345 bob
```

```bash
./client 12345 charlie
```

Clients can then submit editing and formatting commands through the terminal.

For example:

```text
INSERT 0 Hello World
```

```text
BOLD 0 5
```

```text
DOC?
```

## Technical Highlights

This project explores several important systems programming concepts:

- **Inter-process communication** using POSIX named pipes
- **Concurrency** using POSIX threads
- **Process signalling** using UNIX real-time signals
- **Dynamic memory management** in C
- **Client-server architecture**
- **Concurrent command processing**
- **Document versioning**
- **State synchronisation**
- **Role-based access control**
- **Command parsing and validation**
- **Resource cleanup and graceful termination**

One of the main challenges is maintaining a consistent document state when multiple clients submit edits against the same version of the document. The server therefore acts as the authoritative source of truth and coordinates how edits are applied and distributed.

## Limitations

This project was designed as a systems programming exercise rather than a production-ready collaborative editor.

Communication occurs locally using POSIX IPC mechanisms rather than network sockets, so the system is intended to demonstrate operating-system and concurrency concepts rather than provide an internet-based collaborative editing service.

The editor also supports a defined subset of Markdown functionality rather than the complete Markdown specification.

## Acknowledgements

Originally developed as part of **COMP2017 Systems Programming** at the **University of Sydney**.

The project specification, required interfaces, and communication protocol were provided as part of the course assignment. The implementation in this repository was developed for the assignment.
