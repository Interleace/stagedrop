/*
 * stagedrop: Minimaler Datei- und Code-Snippet-Transporter
 *
 * Ein kurzer Impuls,
 * Dateien durch das Netz gesandt,
 * Sanft auf dem Schreibtisch.
 */

#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    DEFAULT_PORT = 5005,
    BUF_SIZE = 65536,
    MAX_NAME_LEN = 256
};

static const uint8_t MAGIC[4] = {'S', 'D', 'R', 'P'};

/*
 * Fehler zieht vorbei,
 * Das Programm hält plötzlich an,
 * Ende aller Dinge.
 */
static void die(const char *s)
{
    perror(s);
    exit(EXIT_FAILURE);
}

/*
 * Byte für Byte am Draht,
 * Vollständig und ohne Hast,
 * Erreicht es das Ziel.
 */
static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void pack_u64(uint8_t *b, uint64_t val)
{
    for (int i = 0; i < 8; i++) {
        b[i] = (uint8_t)(val >> ((7 - i) * 8));
    }
}

static uint64_t unpack_u64(const uint8_t *b)
{
    uint64_t val = 0;
    for (int i = 0; i < 8; i++) {
        val = (val << 8) | b[i];
    }
    return val;
}

static const char *clean_filename(const char *path)
{
    const char *p1 = strrchr(path, '/');
    const char *p2 = strrchr(path, '\\');
    const char *res = path;
    if (p1 && p1 + 1 > res) res = p1 + 1;
    if (p2 && p2 + 1 > res) res = p2 + 1;
    return res;
}

/*
 * Datei oder Text,
 * Wandert durch das Netz hinweg,
 * Fällt beim Nachbarn ab.
 */
static int run_tx(const char *ip, int port, const char *file_path)
{
    FILE *in_f = NULL;
    uint64_t file_size = 0;
    const char *send_name = "-";

    if (file_path && strcmp(file_path, "-") != 0) {
        struct stat st;
        if (stat(file_path, &st) < 0) die("stat");
        file_size = (uint64_t)st.st_size;
        in_f = fopen(file_path, "rb");
        if (!in_f) die("fopen");
        send_name = clean_filename(file_path);
    } else {
        /* Lesen von Stdin in temporäre Datei für exakte Größenermittlung */
        in_f = tmpfile();
        if (!in_f) die("tmpfile");
        char buf[BUF_SIZE];
        size_t r;
        while ((r = fread(buf, 1, sizeof(buf), stdin)) > 0) {
            if (fwrite(buf, 1, r, in_f) != r) die("fwrite tmp");
            file_size += r;
        }
        rewind(in_f);
        send_name = "-";
    }

    uint16_t name_len = (uint16_t)strlen(send_name);
    if (name_len > MAX_NAME_LEN) name_len = MAX_NAME_LEN;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) die("socket");

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);

    if (inet_pton(AF_INET, ip, &dst.sin_addr) != 1) {
        fprintf(stderr, "Ungültige IP: %s\n", ip);
        return EXIT_FAILURE;
    }

    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) < 0)
        die("connect");

    /* Header: MAGIC(4) | NAME_LEN(2) | FILE_SIZE(8) | NAME(N) */
    uint8_t hdr[14];
    memcpy(hdr, MAGIC, 4);
    hdr[4] = (uint8_t)(name_len >> 8);
    hdr[5] = (uint8_t)name_len;
    pack_u64(hdr + 6, file_size);

    if (send_all(fd, hdr, sizeof(hdr)) < 0) die("send header");
    if (send_all(fd, send_name, name_len) < 0) die("send name");

    fprintf(stderr, "tx: Sende '%s' (%" PRIu64 " Bytes) -> %s:%d\n", send_name, file_size, ip, port);

    char buf[BUF_SIZE];
    uint64_t remain = file_size;
    while (remain > 0) {
        size_t chunk = (remain > sizeof(buf)) ? sizeof(buf) : (size_t)remain;
        size_t r = fread(buf, 1, chunk, in_f);
        if (r == 0) break;
        if (send_all(fd, buf, r) < 0) die("send payload");
        remain -= r;
    }

    fclose(in_f);
    close(fd);
    return EXIT_SUCCESS;
}

/*
 * Warten in der Nacht,
 * Der Datenstrom trifft nun ein,
 * Speicher nimmt ihn auf.
 */
static int run_rx(int port)
{
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) die("socket");

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_port = htons((uint16_t)port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(listen_fd, (struct sockaddr *)&local, sizeof(local)) < 0)
        die("bind");

    if (listen(listen_fd, 5) < 0)
        die("listen");

    fprintf(stderr, "rx: Lauscht auf TCP/%d (Bereit für Empfang)...\n", port);

    for (;;) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) continue;

        uint8_t hdr[14];
        if (recv_all(client_fd, hdr, sizeof(hdr)) < 0 || memcmp(hdr, MAGIC, 4) != 0) {
            close(client_fd);
            continue;
        }

        uint16_t name_len = ((uint16_t)hdr[4] << 8) | hdr[5];
        uint64_t file_size = unpack_u64(hdr + 6);

        char name[MAX_NAME_LEN + 1];
        if (name_len > MAX_NAME_LEN) name_len = MAX_NAME_LEN;
        if (recv_all(client_fd, name, name_len) < 0) {
            close(client_fd);
            continue;
        }
        name[name_len] = '\0';

        const char *safe_name = clean_filename(name);
        FILE *out_f = stdout;
        int is_file = 0;

        if (strcmp(safe_name, "-") != 0 && strlen(safe_name) > 0) {
            out_f = fopen(safe_name, "wb");
            if (!out_f) {
                perror("fopen out");
                close(client_fd);
                continue;
            }
            is_file = 1;
            fprintf(stderr, "rx: Empfange Datei '%s' (%" PRIu64 " Bytes)...\n", safe_name, file_size);
        }

        char buf[BUF_SIZE];
        uint64_t remain = file_size;
        while (remain > 0) {
            size_t chunk = (remain > sizeof(buf)) ? sizeof(buf) : (size_t)remain;
            ssize_t n = read(client_fd, buf, chunk);
            if (n <= 0) break;
            fwrite(buf, 1, (size_t)n, out_f);
            remain -= (size_t)n;
        }

        fflush(out_f);
        if (is_file) {
            fclose(out_f);
            fprintf(stderr, "rx: Fertig gespeichert unter '%s'.\n", safe_name);
        }

        close(client_fd);
    }

    close(listen_fd);
    return EXIT_SUCCESS;
}

/*
 * Ein Befehl entscheidet,
 * Ob du sendest oder lauschst,
 * Einfachheit gewinnt.
 */
int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "tx") == 0) {
        int port = (argc >= 4 && atoi(argv[3]) > 0) ? atoi(argv[3]) : DEFAULT_PORT;
        const char *path = (argc >= 5) ? argv[4] : "-";
        return run_tx(argv[2], port, path);
    }

    if (argc >= 2 && strcmp(argv[1], "rx") == 0) {
        int port = (argc >= 3) ? atoi(argv[2]) : DEFAULT_PORT;
        return run_rx(port);
    }

    fprintf(stderr,
        "Nutzung:\n"
        "  Empfänger (Daemon):  %s rx [port]\n"
        "  Sender (Datei):      %s tx <ziel-ip> [port] /pfad/zur/datei\n"
        "  Sender (Snippet):    %s tx <ziel-ip> [port] -\n",
        argv[0], argv[0], argv[0]);

    return EXIT_FAILURE;
}
