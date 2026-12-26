#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include "crypto.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void get_config_dir(char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(out, sz, "%s/phone-control", xdg);
    } else if (home && home[0]) {
        snprintf(out, sz, "%s/.config/phone-control", home);
    } else {
        snprintf(out, sz, "/tmp/phone-control");
    }
}

static void ensure_config_dir(void) {
    char dir[512];
    get_config_dir(dir, sizeof(dir));
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", dir);
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = '\0';
        mkdir(parent, 0700);
    }
    mkdir(dir, 0700);
}

bool pc_load_or_create_token(char *out, size_t out_sz, bool create_if_missing) {
    char dir[512], path[600];
    get_config_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/token", dir);

    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(out, (int)out_sz, f)) {
            size_t n = strlen(out);
            while (n > 0 && (out[n-1] == '\n' || out[n-1] == '\r' || out[n-1] == ' ')) {
                out[--n] = '\0';
            }
            fclose(f);
            if (n >= 16) return true;
        } else {
            fclose(f);
        }
    }

    if (!create_if_missing) return false;
    ensure_config_dir();

    uint8_t rnd[32];
    int ufd = open("/dev/urandom", O_RDONLY);
    if (ufd < 0) return false;
    ssize_t r = read(ufd, rnd, sizeof(rnd));
    close(ufd);
    if (r != (ssize_t)sizeof(rnd)) return false;

    static const char hex[] = "0123456789abcdef";
    if (out_sz < 65) return false;
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = hex[rnd[i] >> 4];
        out[i * 2 + 1] = hex[rnd[i] & 0xF];
    }
    out[64] = '\0';

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    ssize_t w = write(fd, out, 64);
    (void)write(fd, "\n", 1);
    close(fd);
    return w == 64;
}

bool pc_load_last_host(char *out, size_t out_sz) {
    char dir[512], path[600];
    get_config_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/last_host", dir);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = false;
    if (fgets(out, (int)out_sz, f)) {
        size_t n = strlen(out);
        while (n > 0 && (out[n-1] == '\n' || out[n-1] == '\r' || out[n-1] == ' ')) out[--n] = '\0';
        ok = (n > 0);
    }
    fclose(f);
    return ok;
}

void pc_save_last_host(const char *host) {
    if (!host || !host[0]) return;
    ensure_config_dir();
    char dir[512], path[600];
    get_config_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/last_host", dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        (void)write(fd, host, strlen(host));
        (void)write(fd, "\n", 1);
        close(fd);
    }
}

bool pc_load_volume(int *out) {
    char dir[512], path[600];
    get_config_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/volume", dir);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fscanf(f, "%d", out) == 1;
    fclose(f);
    return ok;
}

void pc_save_volume(int percent) {
    ensure_config_dir();
    char dir[512], path[600];
    get_config_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/volume", dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        dprintf(fd, "%d\n", percent);
        close(fd);
    }
}

bool pc_net_read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n == 0) return false;
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

bool pc_net_write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

bool pc_conn_send(pc_conn_t *c, uint8_t type, const void *payload, uint32_t len) {
    if (!c || c->fd < 0) return false;
    uint8_t hdr[5];
    hdr[0] = type;
    put_u32_be(hdr + 1, len);

    SDL_LockMutex(c->write_mtx);
    bool ok = pc_net_write_exact(c->fd, hdr, sizeof(hdr));
    if (ok && len > 0 && payload) {
        ok = pc_net_write_exact(c->fd, payload, len);
    }
    SDL_UnlockMutex(c->write_mtx);
    return ok;
}

static int tcp_connect(const char *host, int port) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0) {
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            // Clear timeouts for live streaming
            struct timeval zero = { 0, 0 };
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &zero, sizeof(zero));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &zero, sizeof(zero));

            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            int buf = 512 * 1024;
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static bool do_handshake(int fd, const char *token, const pc_session_cfg_t *cfg) {
    uint8_t hello[40];
    if (!pc_net_read_exact(fd, hello, sizeof(hello))) {
        return false;
    }
    if (memcmp(hello, PC_MAGIC, 4) != 0) {
        fprintf(stderr, "[net] bad server magic\n");
        return false;
    }
    uint32_t flags = get_u32_be(hello + 4);
    const uint8_t *nonce = hello + 8;

    uint8_t proof[32];
    memset(proof, 0, sizeof(proof));
    if (flags & PC_FLAG_AUTH_REQUIRED) {
        if (!token || !token[0]) {
            fprintf(stderr, "[net] server requires auth token (~/.config/phone-control/token missing)\n");
            return false;
        }
        pc_hmac_sha256((const uint8_t *)token, strlen(token), nonce, 32, proof);
    }
    if (!pc_net_write_exact(fd, proof, sizeof(proof))) {
        return false;
    }

    uint8_t auth_status = 1;
    if (!pc_net_read_exact(fd, &auth_status, 1)) {
        return false;
    }
    if (auth_status != 0) {
        fprintf(stderr, "[net] authentication rejected (token mismatch)\n");
        return false;
    }

    if (cfg) {
        uint8_t scfg[20];
        put_u32_be(scfg + 0, cfg->max_size);
        put_u32_be(scfg + 4, cfg->bitrate);
        put_u16_be(scfg + 8, cfg->fps);
        scfg[10] = cfg->video_codec;
        scfg[11] = cfg->audio_mode;
        put_u32_be(scfg + 12, cfg->flags);
        put_u32_be(scfg + 16, 0);
        if (!pc_net_write_exact(fd, scfg, sizeof(scfg))) {
            return false;
        }
    }
    return true;
}

bool pc_conn_open_tcp(pc_conn_t *c, const char *host, int port, const char *token, const pc_session_cfg_t *cfg) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->server_pid = -1;

    int fd = tcp_connect(host, port);
    if (fd < 0) return false;

    if (!do_handshake(fd, token, cfg)) {
        close(fd);
        return false;
    }

    c->fd = fd;
    c->write_mtx = SDL_CreateMutex();
    return true;
}

static int run_cmd_capture(const char *cmd, char *out, size_t out_sz) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t total = 0;
    if (out && out_sz > 0) {
        out[0] = '\0';
        while (total + 1 < out_sz) {
            size_t n = fread(out + total, 1, out_sz - 1 - total, fp);
            if (n == 0) break;
            total += n;
        }
        out[total] = '\0';
    }
    int status = pclose(fp);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool pc_find_dex_path(char *out, size_t out_sz) {
    const char *env = getenv("PHONE_CONTROL_DEX");
    if (env && access(env, R_OK) == 0) {
        snprintf(out, out_sz, "%s", env);
        return true;
    }

    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            char cand[600];
            snprintf(cand, sizeof(cand), "%s/phone-control-server.dex", exe);
            if (access(cand, R_OK) == 0) {
                snprintf(out, out_sz, "%s", cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/../share/phone-control/phone-control-server.dex", exe);
            if (access(cand, R_OK) == 0) {
                snprintf(out, out_sz, "%s", cand);
                return true;
            }
        }
    }

    if (access("build/phone-control-server.dex", R_OK) == 0) {
        snprintf(out, out_sz, "build/phone-control-server.dex");
        return true;
    }

    const char *home = getenv("HOME");
    if (home) {
        char cand[600];
        snprintf(cand, sizeof(cand), "%s/.local/share/phone-control/phone-control-server.dex", home);
        if (access(cand, R_OK) == 0) {
            snprintf(out, out_sz, "%s", cand);
            return true;
        }
    }
    return false;
}

bool pc_adb_find_device(const char *requested_serial, char *out_serial, size_t out_sz) {
    if (requested_serial && requested_serial[0]) {
        snprintf(out_serial, out_sz, "%s", requested_serial);
        return true;
    }
    char buf[4096];
    if (run_cmd_capture("adb devices 2>/dev/null", buf, sizeof(buf)) != 0) {
        return false;
    }

    char first_any[128] = {0};
    char first_usb[128] = {0};
    char *line = strtok(buf, "\n");
    while (line) {
        if (strncmp(line, "List of", 7) != 0) {
            char serial[128], state[64];
            if (sscanf(line, "%127s %63s", serial, state) == 2 && strcmp(state, "device") == 0) {
                if (!first_any[0]) snprintf(first_any, sizeof(first_any), "%s", serial);
                // Prefer physical USB device over wireless ADB and emulators
                if (!strchr(serial, ':') && !strstr(serial, "_adb") && strncmp(serial, "emulator-", 9) != 0 && !first_usb[0]) {
                    snprintf(first_usb, sizeof(first_usb), "%s", serial);
                }
            }
        }
        line = strtok(NULL, "\n");
    }

    const char *pick = first_usb[0] ? first_usb : first_any;
    if (!pick[0]) return false;
    snprintf(out_serial, out_sz, "%s", pick);
    return true;
}

static bool adb_push_dex(const char *serial, const char *dex_path) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "adb -s '%s' push '%s' /data/local/tmp/phone-control-server.dex >/dev/null 2>&1",
             serial, dex_path);
    return run_cmd_capture(cmd, NULL, 0) == 0;
}

bool pc_conn_open_adb(pc_conn_t *c, const char *serial, const char *dex_path, const pc_session_cfg_t *cfg) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->server_pid = -1;
    snprintf(c->serial, sizeof(c->serial), "%s", serial);

    if (!adb_push_dex(serial, dex_path)) {
        fprintf(stderr, "[adb] failed to push server dex\n");
        return false;
    }

    int local_port = 27183 + (getpid() % 100);
    char sock_name[64];
    snprintf(sock_name, sizeof(sock_name), "phonecontrol_%d", getpid() % 10000);

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "adb -s '%s' forward tcp:%d localabstract:%s >/dev/null 2>&1",
             serial, local_port, sock_name);
    if (run_cmd_capture(cmd, NULL, 0) != 0) {
        fprintf(stderr, "[adb] port forward failed\n");
        return false;
    }
    c->forwarded_port = local_port;
    c->used_adb_forward = true;

    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        char shell_cmd[512];
        snprintf(shell_cmd, sizeof(shell_cmd),
                 "CLASSPATH=/data/local/tmp/phone-control-server.dex app_process / dev.phonecontrol.Server --socket %s",
                 sock_name);
        execlp("adb", "adb", "-s", serial, "shell", shell_cmd, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        pc_conn_close(c);
        return false;
    }
    c->server_pid = pid;

    // Wait for server socket to start accepting (typically ~120ms)
    int fd = -1;
    for (int attempt = 0; attempt < 50; attempt++) {
        fd = tcp_connect("127.0.0.1", local_port);
        if (fd >= 0) {
            if (do_handshake(fd, NULL, cfg)) {
                break;
            }
            close(fd);
            fd = -1;
        }
        // Check if server died early
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) == pid) {
            c->server_pid = -1;
            break;
        }
        usleep(60 * 1000);
    }

    if (fd < 0) {
        fprintf(stderr, "[adb] timed out connecting to phone server\n");
        pc_conn_close(c);
        return false;
    }

    c->fd = fd;
    c->write_mtx = SDL_CreateMutex();
    return true;
}

void pc_conn_close(pc_conn_t *c) {
    if (!c) return;
    if (c->fd >= 0) {
        shutdown(c->fd, SHUT_RDWR);
        close(c->fd);
        c->fd = -1;
    }
    if (c->write_mtx) {
        SDL_DestroyMutex(c->write_mtx);
        c->write_mtx = NULL;
    }
    if (c->server_pid > 0) {
        // Give remote server a brief window to notice socket EOF and restore display power/settings cleanly
        for (int i = 0; i < 25; i++) {
            if (waitpid(c->server_pid, NULL, WNOHANG) == c->server_pid) {
                c->server_pid = -1;
                break;
            }
            usleep(20 * 1000);
        }
    }
    if (c->server_pid > 0) {
        kill(c->server_pid, SIGTERM);
        for (int i = 0; i < 10; i++) {
            if (waitpid(c->server_pid, NULL, WNOHANG) == c->server_pid) {
                c->server_pid = -1;
                break;
            }
            usleep(20 * 1000);
        }
        if (c->server_pid > 0) {
            kill(c->server_pid, SIGKILL);
            waitpid(c->server_pid, NULL, 0);
            c->server_pid = -1;
        }
    }
    if (c->used_adb_forward && c->serial[0] && c->forwarded_port > 0) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "adb -s '%s' forward --remove tcp:%d >/dev/null 2>&1",
                 c->serial, c->forwarded_port);
        (void)run_cmd_capture(cmd, NULL, 0);
        c->used_adb_forward = false;
    }
}

static bool tcp_probe(const char *host, int port) {
    if (!host || !host[0]) return false;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0) return false;

    bool ok = false;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        int fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            ok = true;
        } else if (errno == EINPROGRESS) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
            if (select(fd + 1, NULL, &wfds, NULL, &tv) > 0) {
                int err = 0;
                socklen_t elen = sizeof(err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
                    ok = true;
                }
            }
        }
        close(fd);
        if (ok) break;
    }
    freeaddrinfo(res);
    return ok;
}

bool pc_daemon_start(const char *serial, const char *dex_path, int port, char *out_host, size_t out_host_sz) {
    char token[128];
    if (!pc_load_or_create_token(token, sizeof(token), true)) {
        fprintf(stderr, "[daemon] failed to create auth token\n");
        return false;
    }
    if (!adb_push_dex(serial, dex_path)) {
        fprintf(stderr, "[daemon] failed to push dex\n");
        return false;
    }

    // Push token securely (0600) and launch detached daemon
    char dir[512], tok_path[600], cmd[1536];
    get_config_dir(dir, sizeof(dir));
    snprintf(tok_path, sizeof(tok_path), "%s/token", dir);

    snprintf(cmd, sizeof(cmd),
             "adb -s '%s' push '%s' /data/local/tmp/.pc_token >/dev/null 2>&1 && "
             "adb -s '%s' shell 'chmod 600 /data/local/tmp/.pc_token; "
             "pkill -f \"^app_process.*dev\\.phonecontrol\\.Server.*--daemon\" 2>/dev/null || true; sleep 0.2; "
             "CLASSPATH=/data/local/tmp/phone-control-server.dex nohup setsid app_process / dev.phonecontrol.Server --daemon --port %d --token-file /data/local/tmp/.pc_token </dev/null >/data/local/tmp/.pc_daemon.log 2>&1 & true'",
             serial, tok_path, serial, port);
    if (run_cmd_capture(cmd, NULL, 0) != 0) {
        fprintf(stderr, "[daemon] failed to launch daemon via adb\n");
        return false;
    }

    usleep(400 * 1000);

    // Discover phone's Wi-Fi and Tailscale IPs
    char ips[1024] = {0};
    snprintf(cmd, sizeof(cmd),
             "adb -s '%s' shell 'ip -o -4 addr show | awk \"{print \\$2, \\$4}\" | cut -d/ -f1' 2>/dev/null",
             serial);
    run_cmd_capture(cmd, ips, sizeof(ips));

    char wifi_ip[64] = {0}, ts_ip[64] = {0}, other_ip[64] = {0};
    char *line = strtok(ips, "\n");
    while (line) {
        char iface[64], ip[64];
        if (sscanf(line, "%63s %63s", iface, ip) == 2 && strcmp(ip, "127.0.0.1") != 0) {
            if (strncmp(iface, "wlan", 4) == 0 && !wifi_ip[0]) {
                snprintf(wifi_ip, sizeof(wifi_ip), "%s", ip);
            } else if (strncmp(iface, "tun", 3) == 0 && !ts_ip[0]) {
                snprintf(ts_ip, sizeof(ts_ip), "%s", ip);
            } else if (!other_ip[0]) {
                snprintf(other_ip, sizeof(other_ip), "%s", ip);
            }
        }
        line = strtok(NULL, "\n");
    }

    // Pick the first actually reachable IP (prefers direct Wi-Fi LAN, falls back to Tailscale/VPN)
    const char *best = "";
    const char *cands[3] = { wifi_ip, ts_ip, other_ip };
    for (int i = 0; i < 3; i++) {
        if (cands[i][0] && tcp_probe(cands[i], port)) {
            best = cands[i];
            break;
        }
    }
    if (!best[0]) {
        best = wifi_ip[0] ? wifi_ip : (ts_ip[0] ? ts_ip : other_ip);
    }
    if (best[0]) {
        pc_save_last_host(best);
        if (out_host && out_host_sz > 0) snprintf(out_host, out_host_sz, "%s", best);
    }

    // Verify daemon is alive on device
    char check[256] = {0};
    snprintf(cmd, sizeof(cmd), "adb -s '%s' shell 'pgrep -f \"^app_process.*dev\\.phonecontrol\\.Server.*--daemon\"' 2>/dev/null", serial);
    run_cmd_capture(cmd, check, sizeof(check));
    if (!check[0]) {
        fprintf(stderr, "[daemon] server did not stay running; check /data/local/tmp/.pc_daemon.log\n");
        return false;
    }

    printf("Daemon running on port %d (pid %s).\n", port, strtok(check, "\r\n"));
    if (wifi_ip[0]) printf("  Wi-Fi IP:     %s\n", wifi_ip);
    if (ts_ip[0])   printf("  Tailscale IP: %s\n", ts_ip);
    if (best[0])    printf("Saved default wireless host: %s\n", best);
    return true;
}

bool pc_daemon_stop(const char *host, int port, const char *serial) {
    char token[128] = {0};
    char resolved_host[128] = {0};
    if (host && host[0]) {
        snprintf(resolved_host, sizeof(resolved_host), "%s", host);
    } else {
        pc_load_last_host(resolved_host, sizeof(resolved_host));
    }

    if (resolved_host[0] && pc_load_or_create_token(token, sizeof(token), false)) {
        pc_conn_t c;
        pc_session_cfg_t cfg = { 0, 1000000, 30, PC_VCODEC_H264, PC_AUDIO_OFF, 0 };
        if (pc_conn_open_tcp(&c, resolved_host, port, token, &cfg)) {
            pc_conn_send(&c, CMD_STOP_DAEMON, NULL, 0);
            usleep(100 * 1000);
            pc_conn_close(&c);
            printf("Stopped remote daemon at %s:%d\n", resolved_host, port);
            return true;
        }
    }

    char adb_serial[128];
    if (pc_adb_find_device(serial, adb_serial, sizeof(adb_serial))) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "adb -s '%s' shell 'pkill -f \"^app_process.*dev\\.phonecontrol\\.Server.*--daemon\"' 2>/dev/null", adb_serial);
        run_cmd_capture(cmd, NULL, 0);
        printf("Stopped daemon via ADB (%s)\n", adb_serial);
        return true;
    }
    fprintf(stderr, "[daemon] could not reach daemon to stop it\n");
    return false;
}
