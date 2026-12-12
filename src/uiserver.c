/*
 * uiserver.c - serve the live machine to a browser.
 *
 * Two routes and nothing else: "/" is the interface, "/telemetry.json" is the
 * shared telemetry block as it is right now. The interface is not a mock; it
 * is reading the safety loop's own counters.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "vigil.h"
#include "vg_telemetry.h"
#include "vg_json.h"

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long  n;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    buf[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return buf;
}

/* The interface shows the actuator itself, not a copy of it. This process
 * reads the plant directly, so the safety loop never does I/O for a chart. */
static void mirror_plant(vg_telemetry_t *t)
{
    int fd = open(VG_PLANT_PATH, O_RDWR);
    vg_plant_state_t st;

    if (fd < 0)
        return;
    memset(&st, 0, sizeof(st));
    if (devctl(fd, DCMD_VG_GET_STATE, &st, sizeof(st), NULL) != -1) {
        t->seq++;
        t->position         = st.position;
        t->applied_velocity = st.applied_velocity;
        t->cmd_velocity     = st.command_velocity;
        t->seq++;
    }
    close(fd);
}

static void respond(int fd, const char *status, const char *type,
                    const char *body, size_t len)
{
    char head[256];
    int  n = snprintf(head, sizeof(head),
                      "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                      "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                      status, type, len);
    write(fd, head, (size_t)n);
    write(fd, body, len);
}

int main(int argc, char **argv)
{
    const char *ui_path = argc > 1 ? argv[1] : "ui/index.html";
    vg_telemetry_t *tel;
    int srv, on = 1;
    struct sockaddr_in addr;

    tel = vg_telemetry_open(0, 100);
    if (!tel) {
        fprintf(stderr, "uiserver: no telemetry block: %s\n", strerror(errno));
        return 1;
    }

    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("uiserver: socket"); return 1; }
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(8080);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("uiserver: bind"); return 1; }
    if (listen(srv, 16) < 0) { perror("uiserver: listen"); return 1; }

    printf("uiserver: http://0.0.0.0:8080/ serving %s and /telemetry.json\n", ui_path);
    fflush(stdout);

    for (;;) {
        int fd = accept(srv, NULL, NULL);
        char req[1024];
        ssize_t n;

        if (fd < 0) continue;
        n = read(fd, req, sizeof(req) - 1);
        if (n > 0) {
            char *sp1, *sp2;
            req[n] = 0;
            sp1 = strchr(req, ' ');
            sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
            if (sp1 && sp2) {
                *sp2 = 0;
                if (!strncmp(sp1 + 1, "/telemetry.json", 15)) {
                    char *body = malloc(16384);
                    int len;
                    mirror_plant(tel);
                    len = vg_json(body, 16384, tel);
                    respond(fd, "200 OK", "application/json", body, (size_t)len);
                    free(body);
                } else {
                    size_t len = 0;
                    char *body = slurp(ui_path, &len);
                    if (body) {
                        respond(fd, "200 OK", "text/html; charset=utf-8", body, len);
                        free(body);
                    } else {
                        const char *m = "interface not found";
                        respond(fd, "404 Not Found", "text/plain", m, strlen(m));
                    }
                }
            }
        }
        close(fd);
    }
    return 0;
}
