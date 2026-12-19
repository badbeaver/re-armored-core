/* Discord: "Playing Armored Core" (or whichever game runs) on the player's profile.
 *
 * Discord only recognises games whose program it knows, and this one is not among them. But
 * the Discord app on this computer accepts a status from any program over its local
 * connection (a named pipe on Windows, a socket on Linux): the "Rich Presence" protocol.
 * Nothing goes over the internet from here. The status names Discord's own entry for the
 * PS1 game (its id is in game.txt, from Discord's public list of detectable games), shows
 * whether a mission is on, and the time played.
 *
 * Protocol: frames of opcode (u32), length (u32), JSON. 0: handshake {"v":1,"client_id"},
 * answered by a READY event; 1: commands (SET_ACTIVITY), each answered. Closing the
 * connection clears the status. A thread does the talking, so a missing or busy Discord never
 * holds up the game; without Discord it tries again every 15 seconds. */
#include "hw.h"
#include "game.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE Conn;
#define NO_CONN INVALID_HANDLE_VALUE
#else
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
typedef int Conn;
#define NO_CONN (-1)
#endif

extern int g_discord;           /* the option (input.c) */
static SDL_AtomicInt want;                 /* 0: none, 1: menus, 2: mission */

/* ---- the connection ----------------------------------------------------------------- */

#ifdef _WIN32
static Conn open_conn(void) {
    for (int i = 0; i < 10; i++) {
        char name[64];
        snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return NO_CONN;
}
static int put(Conn c, const void *p, int n) { DWORD w; return WriteFile(c, p, (DWORD)n, &w, NULL) && (int)w == n; }
static int get(Conn c, void *p, int n) {
    for (DWORD got = 0, r; got < (DWORD)n; got += r)
        if (!ReadFile(c, (char *)p + got, (DWORD)n - got, &r, NULL) || !r) return 0;
    return 1;
}
static void close_conn(Conn c) { CloseHandle(c); }
static unsigned my_pid(void) { return (unsigned)GetCurrentProcessId(); }
#else
static Conn open_conn(void) {
    /* where Discord's socket is: its own folder, or that of a Flatpak or Snap install */
    static const char *const sub[] = {"", "app/com.discordapp.Discord/", "snap.discord/", ".flatpak/dev.vencord.Vesktop/xdg-run/"};
    const char *env[] = {getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), getenv("TMP"), getenv("TEMP"), "/tmp"};
    for (int e = 0; e < 5; e++) {
        if (!env[e] || !*env[e]) continue;
        for (int s = 0; s < 4; s++)
            for (int i = 0; i < 10; i++) {
                struct sockaddr_un a = {.sun_family = AF_UNIX};
                snprintf(a.sun_path, sizeof a.sun_path, "%s/%sdiscord-ipc-%d", env[e], sub[s], i);
                int fd = socket(AF_UNIX, SOCK_STREAM, 0);
                if (fd < 0) return NO_CONN;
                if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
                close(fd);
            }
    }
    return NO_CONN;
}
static int put(Conn c, const void *p, int n) {
    for (int done = 0, w; done < n; done += w)
        if ((w = (int)send(c, (const char *)p + done, (size_t)(n - done), MSG_NOSIGNAL)) <= 0) return 0;
    return 1;
}
static int get(Conn c, void *p, int n) {
    for (int got = 0, r; got < n; got += r)
        if ((r = (int)recv(c, (char *)p + got, (size_t)(n - got), 0)) <= 0) return 0;
    return 1;
}
static void close_conn(Conn c) { close(c); }
static unsigned my_pid(void) { return (unsigned)getpid(); }
#endif

/* Send a frame and read the answer (its end into buf, as text). 0: the connection is gone. */
static int talk(Conn c, uint32_t op, const char *json, char *buf, int size) {
    uint32_t hdr[2] = {op, (uint32_t)strlen(json)};   /* little-endian on every target here */
    if (!put(c, hdr, 8) || !put(c, json, (int)hdr[1]) || !get(c, hdr, 8)) return 0;
    if (hdr[0] == 2) return 0;                          /* closed by Discord (wrong id, ...) */
    int len = 0;                                        /* keep the end: "evt" comes last */
    for (uint32_t left = hdr[1]; left; ) {
        char tmp[512];
        int n = left > sizeof tmp ? (int)sizeof tmp : (int)left;
        if (!get(c, tmp, n)) return 0;
        left -= (uint32_t)n;
        for (int i = 0; i < n; i++) {
            if (len == size - 1) { memmove(buf, buf + 1, (size_t)len - 1); len--; }
            buf[len++] = tmp[i];
        }
    }
    buf[len] = 0;
    return 1;
}

static int set_activity(Conn c, int state, long long start) {
    static unsigned nonce;
    char json[512], reply[256];
    snprintf(json, sizeof json,
             "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%u\",\"args\":{\"pid\":%u,\"activity\":"
             "{\"details\":\"%s\",\"timestamps\":{\"start\":%lld}}}}",
             ++nonce, my_pid(), state == 2 ? "In a mission" : "In the menus", start);
    if (!talk(c, 1, json, reply, sizeof reply)) return 0;
    if (getenv("AC_DISCORD_LOG") || strstr(reply, "\"ERROR\"")) fprintf(stderr, "[discord] %s\n", reply);
    return 1;
}

static int SDLCALL worker(void *arg) {
    (void)arg;
    long long start = (long long)time(NULL);
    char hello[80];
    snprintf(hello, sizeof hello, "{\"v\":1,\"client_id\":\"%s\"}", GI->discord);
    for (;;) {
        while (!SDL_GetAtomicInt(&want)) SDL_Delay(500);
        Conn c = open_conn();
        char reply[256];
        if (c == NO_CONN || !talk(c, 0, hello, reply, sizeof reply) || !strstr(reply, "READY")) {
            if (c != NO_CONN) close_conn(c);
            SDL_Delay(15000);
            continue;
        }
        fprintf(stderr, "[discord] connected\n");
        int shown = 0;
        for (;;) {
            int w = SDL_GetAtomicInt(&want);
            if (!w) break;                              /* turned off: closing clears it */
            if (w != shown) {
                if (!set_activity(c, w, start)) break;
                shown = w;
            }
            SDL_Delay(1000);
        }
        close_conn(c);
    }
    return 0;
}

/* Every video frame: what the status should say. */
void discord_vblank(void) {
    static int started;
    if (g_headless) return;
    SDL_SetAtomicInt(&want, !g_discord ? 0 : aim_in_mission() ? 2 : 1);
    if (!started && g_discord && GI->discord) {
        started = 1;
        SDL_Thread *t = SDL_CreateThread(worker, "discord", NULL);
        if (t) SDL_DetachThread(t);
    }
}
