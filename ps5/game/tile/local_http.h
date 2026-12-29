// SPDX-License-Identifier: GPL-3.0-or-later
// The little HTTP that the tile's picture needs: one request to ShadowMountPlus' interface on this console (its
// docs/api.md), and one string or flag out of the answer. Plain C, for the title (tile_refresh.cpp) and the helper
// (tile_helper.c). Never leaves 127.0.0.1.
#pragma once
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { kLoaderPort = 9021, kShadowMountPort = 10101, kAnswerMost = 8 << 20 };

// A connection to a port of this console, or -1 (errno).
static inline int local_connect(int port, int seconds) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval time;
    memset(&time, 0, sizeof time);
    time.tv_sec = seconds;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &time, sizeof time);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &time, sizeof time);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((unsigned short)port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (const struct sockaddr *)&to, sizeof to) == 0) return fd;
    const int error = errno;
    close(fd);
    errno = error;
    return -1;
}

static inline bool local_send(int fd, const void *data, size_t size) {
    const char *at = (const char *)data;
    while (size > 0) {
        const ssize_t n = send(fd, at, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += n;
        size -= (size_t)n;
    }
    return true;
}

// The HTTP status, or -1 without a whole answer. `body` NULL: GET, else POST with that JSON. `*answer` is the answer's body with a 0
// behind it, to be freed; NULL with -1.
static inline int local_http(int port, const char *route, const char *body, int seconds, char **answer, size_t *size) {
    *answer = NULL;
    *size = 0;
    char head[512];
    const int n = body == NULL
        ? snprintf(head, sizeof head, "GET %s HTTP/1.0\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", route)
        : snprintf(head, sizeof head, "POST %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", route, strlen(body));
    if (n <= 0 || (size_t)n >= sizeof head) return -1;
    const int fd = local_connect(port, seconds);
    if (fd < 0) return -1;
    char *all = NULL;
    size_t used = 0, room = 0;
    bool whole = false;
    if (local_send(fd, head, (size_t)n) && (body == NULL || local_send(fd, body, strlen(body)))) {
        for (;;) {
            if (room - used < 16384) {
                char *more = room >= kAnswerMost ? NULL : (char *)realloc(all, room + 65536);
                if (more == NULL) break;
                all = more;
                room += 65536;
            }
            const ssize_t got = recv(fd, all + used, room - used - 1, 0);
            if (got < 0 && errno == EINTR) continue;
            if (got < 0) break;
            if (got == 0) {
                whole = true;
                break;
            }
            used += (size_t)got;
        }
    }
    close(fd);
    int status = -1;
    size_t from = 0;
    if (whole && used > 0) {
        all[used] = 0;
        for (size_t i = 0; i + 4 <= used && from == 0; ++i) {
            if (memcmp(all + i, "\r\n\r\n", 4) == 0) from = i + 4;
        }
        if (from == 0 || sscanf(all, "HTTP/%*d.%*d %d", &status) != 1) status = -1;
        if (status >= 0) { // cut short: not an answer
            all[from - 1] = 0;
            const char *length = strcasestr(all, "\r\nContent-Length:");
            if (length != NULL && strtoull(length + 17, NULL, 10) != used - from) status = -1;
        }
    }
    if (status < 0) {
        free(all);
        return -1;
    }
    memmove(all, all + from, used - from + 1);
    *answer = all;
    *size = used - from;
    return status;
}

// The end of the JSON string that starts at the quote `at`, behind its closing quote.
static inline const char *json_string_end(const char *at) {
    for (++at; *at != 0 && *at != '"'; ++at) {
        if (*at == '\\' && at[1] != 0) ++at;
    }
    return *at == '"' ? at + 1 : at;
}

// What stands behind "name": in the object that starts at the brace `object`, not in the objects inside it; NULL without it.
static inline const char *json_value(const char *object, const char *name) {
    const size_t length = strlen(name);
    int depth = 0;
    for (const char *at = object; *at != 0;) {
        if (*at == '"') {
            const char *end = json_string_end(at), *next = end;
            while (*next == ' ' || *next == '\n' || *next == '\r' || *next == '\t') ++next;
            if (depth == 1 && *next == ':' && (size_t)(end - at) == length + 2 && memcmp(at + 1, name, length) == 0) {
                for (++next; *next == ' ' || *next == '\n' || *next == '\r' || *next == '\t';) ++next;
                return next;
            }
            at = end;
            continue;
        }
        if (*at == '{' || *at == '[') ++depth;
        if ((*at == '}' || *at == ']') && --depth == 0) return NULL;
        ++at;
    }
    return NULL;
}

static inline bool json_true(const char *object, const char *name) {
    const char *value = json_value(object, name);
    return value != NULL && strncmp(value, "true", 4) == 0;
}

// Whether the string `name` is `text`. (json-c writes "/" as "\/".)
static inline bool json_is(const char *object, const char *name, const char *text) {
    const char *at = json_value(object, name);
    if (at == NULL || *at != '"') return false;
    for (++at; *at != 0 && *at != '"'; ++at, ++text) {
        if (*at == '\\') ++at;
        if (*at != *text || *text == 0) return false;
    }
    return *at == '"' && *text == 0;
}

// The entry of a title in the answer to /api/v1/games, or NULL.
static inline const char *json_game(const char *answer, const char *title_id) {
    const char *at = json_value(answer, "games");
    if (at == NULL || *at != '[') return NULL;
    int depth = 0;
    while (*at != 0) {
        if (*at == '"') {
            at = json_string_end(at);
            continue;
        }
        if (*at == '{' && depth == 1 && json_is(at, "title_id", title_id)) return at;
        if (*at == '{' || *at == '[') ++depth;
        if ((*at == '}' || *at == ']') && --depth == 0) return NULL;
        ++at;
    }
    return NULL;
}
