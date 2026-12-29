// SPDX-License-Identifier: GPL-3.0-or-later
// Puts the picture in the title's folder on the home screen's tile (the app's own icon, or the game's original one). The home screen has copies of a title's picture that the title cannot reach
// from its sandbox. So the title starts this small program through the console's payload loader (tile_refresh.cpp). It
//  1. writes the picture from the title's folder over those copies, and is done;
//  2. only when the request allows it (MHF_TILE_REGISTER=1, off by default): waits for the game's end and asks ShadowMountPlus
//     to take the title off the home screen and to look for it again. The folder stays, and the title comes back with the picture
//     that is in it. (How PS5_ArtSwap by griches does it; this is written anew.)
//
// It touches one title, the one that wrote /data/mhforever/tile.request, and of the system's files only copies of icon0.png that are
// there already. It does not open the system's database. Taking a title off deletes its /user/download/<id>: the empty
// container the system makes there (download0.dat, this title never uses it) may go, with anything else in there 2. is left out.
#include "local_http.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

static char g_root[256]; // "" on the console; a folder in the tests
static int g_port = kShadowMountPort, g_second = 1000000;

static const char *place(char *out, size_t size, const char *format, const char *id) {
    char way[256];
    snprintf(way, sizeof way, format, id);
    snprintf(out, size, "%s%s", g_root, way);
    return out;
}

static void say(const char *text, int code) {
    char line[200], path[600];
    const int n = snprintf(line, sizeof line, "%lld %s (%d)\n", (long long)time(NULL), text, code);
    const int fd = open(place(path, sizeof path, "/data/mhforever/tile.log%s", ""), O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    (void)!write(fd, line, (size_t)n);
    close(fd);
}

static bool exists(const char *format, const char *id) {
    char path[600];
    struct stat s;
    return stat(place(path, sizeof path, format, id), &s) == 0;
}

// The whole file, to be freed; NULL when it is not a plain file, empty or not a picture's size.
static char *whole(const char *path, size_t *size, mode_t *mode) {
    struct stat s;
    if (lstat(path, &s) != 0 || !S_ISREG(s.st_mode) || s.st_size <= 0 || s.st_size > 8 << 20) return NULL;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    char *data = (char *)malloc((size_t)s.st_size);
    size_t used = 0;
    for (ssize_t n; data != NULL && used < (size_t)s.st_size && (n = read(fd, data + used, (size_t)s.st_size - used)) > 0;) used += (size_t)n;
    close(fd);
    if (used != (size_t)s.st_size) return free(data), NULL;
    *size = used;
    *mode = s.st_mode & 0777;
    return data;
}

// The picture over one copy, whole or not at all. 0: it is there. ENOENT: there is no copy. Else the error.
static int put_copy(const char *format, const char *id, const char *picture, size_t size) {
    char path[600], temp[610];
    size_t had = 0;
    mode_t mode = 0;
    char *old = whole(place(path, sizeof path, format, id), &had, &mode);
    if (old == NULL) return ENOENT;
    const bool same = had == size && memcmp(old, picture, size) == 0;
    free(old);
    if (same) return 0;
    snprintf(temp, sizeof temp, "%s.tmp", path);
    const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return errno;
    size_t done = 0;
    for (ssize_t n; done < size && (n = write(fd, picture + done, size - done)) > 0;) done += (size_t)n;
    int error = done == size && fchmod(fd, mode) == 0 && fsync(fd) == 0 ? 0 : (errno != 0 ? errno : EIO);
    if (close(fd) != 0 && error == 0) error = errno;
    if (error == 0 && rename(temp, path) != 0) error = errno;
    if (error != 0) unlink(temp);
    return error;
}

static bool put_copies(const char *id) {
    char path[600];
    size_t size = 0;
    mode_t mode = 0;
    char *picture = whole(place(path, sizeof path, "/data/homebrew/%s/sce_sys/icon0.png", id), &size, &mode);
    if (picture == NULL || size < 8 || memcmp(picture, "\x89PNG\r\n\x1a\n", 8) != 0) return free(picture), say("the app's folder has no picture", 0), false;
    const int a = put_copy("/user/appmeta/%s/icon0.png", id, picture, size), b = put_copy("/user/app/%s/icon0.png", id, picture, size);
    const int c = put_copy("/user/app/%s/sce_sys/icon0.png", id, picture, size); // what the home screen's entry names, says PS5_ArtSwap
    free(picture);
    say("copy in appmeta", a);
    say("copy in app", b);
    say("copy in app, sce_sys", c);
    return a == 0 && b == 0 && (c == 0 || c == ENOENT);
}

static bool only_the_container(const char *id) {
    char path[600];
    DIR *folder = opendir(place(path, sizeof path, "/user/download/%s", id));
    if (folder == NULL) return errno == ENOENT;
    bool empty = true;
    for (const struct dirent *e; (e = readdir(folder)) != NULL;) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 && strcmp(e->d_name, "download0.dat") != 0) empty = false;
    }
    closedir(folder);
    return empty;
}

// 1: registered, from its folder in /data/homebrew. 0: not registered. -1: anything else.
static int state_of(const char *id) {
    char *answer, path[64];
    size_t size;
    int state = -1;
    snprintf(path, sizeof path, "/data/homebrew/%s", id);
    if (local_http(g_port, "/api/v1/games", "{\"include_size\":false}", 20, &answer, &size) == 200) {
        const char *game = json_game(answer, id);
        if (game == NULL || !json_true(game, "installed")) {
            state = 0;
        } else if (json_true(game, "managed") && json_true(game, "source_available") && !json_true(game, "installed_pkg") &&
                   json_is(game, "source_type", "folder") && json_is(game, "path", path)) {
            state = 1;
        }
    }
    free(answer);
    return state;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
#ifdef MHF_TILE_TEST
    snprintf(g_root, sizeof g_root, "%s", getenv("MHF_TILE_ROOT"));
    g_port = atoi(getenv("MHF_TILE_PORT"));
    g_second = 10000;
#endif
    // The request: the title's ID, its process, ShadowMountPlus' port, and 1 when the title may be registered again. Read once: started by hand, this does nothing.
    char path[600], id[16] = "", body[64];
    int process = 0, port = 0, registering = 0;
    FILE *request = fopen(place(path, sizeof path, "/data/mhforever/tile.request%s", ""), "r");
    if (request == NULL) return 1;
    const int fields = fscanf(request, "%15s %d %d %d", id, &process, &port, &registering);
    fclose(request);
    unlink(path);
    if (fields != 4 || strlen(id) != 9 || strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") != 4 || strspn(id + 4, "0123456789") != 5 || process <= 1 || port <= 0 || port > 65535) return 1;
    const bool copied = put_copies(id);
    if (registering != 1) return copied ? 0 : 3;

    g_port = port;
    say("waiting for the game to end", process);
    while (kill(process, 0) == 0 || errno != ESRCH) usleep(2 * g_second);
    usleep(5 * g_second);

    // Only what is sure to come back is taken away.
    if (!exists("/data/homebrew/%s/eboot.bin", id) || !exists("/data/homebrew/%s/sce_sys/param.json", id) || !exists("/data/homebrew/%s/sce_sys/icon0.png", id)) return say("left alone: the app's folder is not whole", 0), 2;
    if (!only_the_container(id)) return say("left alone: there is something else in the title's download folder", 0), 2;
    const int state = state_of(id);
    if (state != 1) return say("left alone: ShadowMountPlus does not have the app from its folder", state), 2;

    snprintf(body, sizeof body, "{\"title_id\":\"%s\"}", id);
    const time_t started = time(NULL);
    int status = -1;
    for (int i = 0; i < 60; ++i) { // busy: a game is still closing, or another one runs
        char *answer;
        size_t size;
        status = local_http(g_port, "/api/v1/games/uninstall", body, 30, &answer, &size);
        const char *code = status == 200 ? json_value(answer, "status") : NULL;
        const bool taken = code != NULL && atoi(code) == 0;
        free(answer);
        if (taken || status < 0) break; // without an answer it may have been done: then it must be looked for again
        if (status != 200 && status != 409) return say("ShadowMountPlus did not take the app off", status), 3;
        if (i == 59) return say("the console stayed busy, nothing changed", status), 3;
        usleep(g_second);
    }
    say(status < 0 ? "no answer, looking for the app all the same" : "taken off the home screen", status);
    for (int i = 0; i < 180; ++i) {
        if (i % 30 == 0) {
            char *answer;
            size_t size;
            status = local_http(g_port, "/api/v1/scan", "{\"reset_attempts\":true}", 20, &answer, &size);
            free(answer);
            if (status != 200) say("ShadowMountPlus did not take the search", status);
        }
        usleep(g_second);
        struct stat s; // the list says "installed" a little early; this file is written with the registration
        if (stat(place(path, sizeof path, "/user/app/%s/mount.lnk", id), &s) == 0 && s.st_ctime >= started && state_of(id) == 1) {
            return say("back on the home screen, with the picture", i), 0;
        }
    }
    say("NOT BACK YET: ShadowMountPlus adds it with its next search", 0);
    return 4;
}
