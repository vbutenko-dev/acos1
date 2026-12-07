#include "net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    uint64_t low, high;
} Interval;

static int Range(const char *text, Interval *interval) {
    char copy[64];
    if (strlen(text) >= sizeof(copy)) return 0;
    strcpy(copy, text);
    char *dash = strchr(copy, '-');
    if (dash) *dash++ = '\0';
    return Number(copy, MAX_TIME_MS, &interval->low) &&
           Number(dash ? dash : copy, MAX_TIME_MS, &interval->high) &&
           interval->low <= interval->high;
}

static int Usage(const char *program, int result) {
    printf("Использование: %s IP PORT ID [-t MIN-MAX] [-e MIN-MAX] [-r SEED]\n", program);
    return result;
}

static int ReadReply(int fd, Message request, long long deadline) {
    unsigned char bytes[PACKET_SIZE + 1];  // длинная датаграмма не считается ответом
    for (;;) {
        int size = ReceiveUntil(fd, bytes, sizeof(bytes), deadline);
        if (size <= 0) return size;
        if (size == 1 && bytes[0] == STOP) return -1;
        if (size != PACKET_SIZE) continue;
        Message answer = Decode(bytes);
        if (answer.id == request.id && answer.seq == request.seq) return answer.command;
    }
}

static int Exchange(int fd, Message request, int expected) {
    unsigned char packet[PACKET_SIZE];
    Encode(packet, request);
    long long deadline = NowMs() + PEER_TIMEOUT_MS;

    while (NowMs() < deadline) {
        ssize_t sent = send(fd, packet, sizeof(packet), 0);
        if (sent < 0 && errno == EINTR) continue;
        if (sent != (ssize_t)sizeof(packet)) return -1;
        long long retryAt = NowMs() + RETRY_MS;

        for (;;) {
            int reply = ReadReply(fd, request, retryAt < deadline ? retryAt : deadline);
            if (reply < 0 || reply == expected ||
                (request.command == RELEASE && reply == FINISH)) return reply;
            if (reply == 0) break;
            if (reply == WAIT && request.command != RELEASE) {
                deadline = NowMs() + PEER_TIMEOUT_MS;
            }
        }
    }
    return -1;
}

static int Pause(int fd, Message request, int expected, int ms) {
    long long end = NowMs() + ms;
    while (NowMs() < end) {
        long long heartbeat = NowMs() + HEARTBEAT_MS;
        int reply;
        do {
            reply = ReadReply(fd, request, heartbeat < end ? heartbeat : end);
            if (reply < 0) return 0;
        } while (reply != 0);

        // Повтор предыдущего запроса подтверждает связь во время длинной паузы.
        if (NowMs() < end && Exchange(fd, request, expected) != expected) return 0;
    }
    return 1;
}

static int Run(int fd, int id, Interval think, Interval eat, uint64_t seed) {
    srand((unsigned)(seed ^ (seed >> 32)) + (unsigned)id);
    Message request = {.command = JOIN, .id = (unsigned char)id};
    for (;;) {
        int reply = Exchange(fd, request, request.command == HUNGRY ? EAT : THINK);
        if (reply < 0) return 1;
        if (reply == FINISH) {
            dprintf(1, "Философ %d: выполнил все циклы\n", id);
            return 0;
        }
        int thinking = reply == THINK;
        Interval range = thinking ? think : eat;
        int ms = (int)(range.low + (uint64_t)rand() % (range.high - range.low + 1));
        dprintf(1, "Философ %d: %s (%d мс)\n", id, thinking ? "размышляет" : "ест", ms);
        if (!Pause(fd, request, reply, ms)) return 1;
        request.command = thinking ? HUNGRY : RELEASE;
        ++request.seq;
    }
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "-h") == 0) return Usage(argv[0], 0);
    uint64_t id, seed = 42;
    if (argc < 4 || !Number(argv[3], MAX_PHILOSOPHERS - 1, &id)) return Usage(argv[0], 2);

    Interval think = {100, 500}, eat = {200, 400};
    int option;
    optind = 4;
    while ((option = getopt(argc, argv, "t:e:r:")) != -1) {
        int valid;
        switch (option) {
            case 't': valid = Range(optarg, &think); break;
            case 'e': valid = Range(optarg, &eat); break;
            case 'r': valid = Number(optarg, UINT64_MAX, &seed); break;
            default: valid = 0; break;
        }
        if (!valid) return Usage(argv[0], 2);
    }
    if (optind != argc) return Usage(argv[0], 2);

    int fd = Connect(argv[1], argv[2]);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    int result = Run(fd, (int)id, think, eat, seed);
    if (result) dprintf(2, "Философ %d: связь со столом завершена досрочно\n", (int)id);
    close(fd);
    return result;
}
