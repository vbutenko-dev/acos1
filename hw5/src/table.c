#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum { MAX_OBSERVERS = 32, REGISTER_MS = 30000, DRAIN_MS = 1200 };

typedef enum { OFFLINE, READY, THINKING, WAITING, EATING, DONE } State;

typedef struct {
    struct sockaddr_in address;
    State state;
    long long meals, hungryAt, seenAt;
    uint32_t seq;
    unsigned char request;
} Philosopher;

typedef struct {
    struct sockaddr_in address;
    long long expiresAt;
} Observer;

typedef struct {
    int fd, n, cycles, maxWait, timeLimit;
    Philosopher philosophers[MAX_PHILOSOPHERS];
    Observer observers[MAX_OBSERVERS];
    int queue[MAX_PHILOSOPHERS], waiting;
    int registered, finished;
    long long openedAt, startedAt;
} Table;

static volatile sig_atomic_t stopped;

static void Stop(int signalNumber) {
    stopped = signalNumber;
}

static int SameAddress(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

static void Send(const Table *table, const struct sockaddr_in *address,
                 const void *data, size_t size) {
    // Если датаграмма не дошла, философ повторит запрос, а стол продолжит работу.
    sendto(table->fd, data, size, 0,
           (const struct sockaddr *)address, sizeof(*address));
}

static void SendControl(const Table *table, const struct sockaddr_in *address,
                        unsigned char code) {
    Send(table, address, &code, 1);
}

static int Subscribed(const Observer *observer, long long now) {
    return observer->expiresAt > now;
}

static void Broadcast(const Table *table, const char *line) {
    size_t size = strlen(line);
    long long now = NowMs();
    for (int i = 0; i < MAX_OBSERVERS; ++i) {
        const Observer *observer = &table->observers[i];
        if (Subscribed(observer, now)) Send(table, &observer->address, line, size);
    }
}

static long long Elapsed(const Table *table) {
    return table->startedAt ? NowMs() - table->startedAt : 0;
}

static void Event(Table *table, const char *format, ...) {
    char message[256], line[320];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    snprintf(line, sizeof(line), "[%6lld мс] %s\n", Elapsed(table), message);
    dprintf(1, "%s", line);
    Broadcast(table, line);
}

static void Snapshot(const Table *table, const struct sockaddr_in *address) {
    static const char *states[] = {
        "не подключён", "подключён, ждёт старта", "размышляет", "ждёт вилки",
        "ест", "закончил",
    };
    char line[256];
    snprintf(line, sizeof(line), "Состояние стола: подключилось %d из %d, %s\n",
             table->registered, table->n,
             table->startedAt ? "моделирование идёт" : "ожидаем участников");
    Send(table, address, line, strlen(line));
    for (int id = 0; id < table->n; ++id) {
        const Philosopher *philosopher = &table->philosophers[id];
        snprintf(line, sizeof(line), "Философ %d: %s, поел %lld раз\n",
                 id, states[philosopher->state], philosopher->meals);
        Send(table, address, line, strlen(line));
    }
}

static void Subscribe(Table *table, const struct sockaddr_in *address) {
    long long now = NowMs();
    int slot = -1;
    for (int i = 0; i < MAX_OBSERVERS; ++i) {
        Observer *observer = &table->observers[i];
        if (!Subscribed(observer, now)) {
            if (slot < 0) slot = i;
        } else if (SameAddress(&observer->address, address)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return;
    Observer *observer = &table->observers[slot];
    int newObserver = !Subscribed(observer, now);
    *observer = (Observer){*address, now + 4 * HEARTBEAT_MS};
    SendControl(table, address, ACK);
    if (newObserver) Snapshot(table, address);
}

static void Remember(Philosopher *philosopher, Message message) {
    philosopher->request = message.command;
    philosopher->seq = message.seq;
    philosopher->seenAt = NowMs();
}

static void SendReply(const Table *table, int id) {
    static const unsigned char replies[] = {0, WAIT, THINK, WAIT, EAT, FINISH};
    const Philosopher *philosopher = &table->philosophers[id];
    unsigned char bytes[PACKET_SIZE];
    Encode(bytes, (Message){replies[philosopher->state], (unsigned char)id, philosopher->seq});
    Send(table, &philosopher->address, bytes, sizeof(bytes));
}

static void StartThinking(Table *table, int id) {
    table->philosophers[id].state = THINKING;
    Event(table, "Философ %d: начал размышлять", id);
    SendReply(table, id);
}

static void GiveForks(Table *table) {
    while (table->waiting > 0) {
        int id = table->queue[0];
        int left = (id + table->n - 1) % table->n;
        int right = (id + 1) % table->n;
        // Едящий сосед держит общую вилку. Выдаём только свободную пару.
        if (table->philosophers[left].state == EATING ||
            table->philosophers[right].state == EATING) break;

        --table->waiting;
        memmove(table->queue, table->queue + 1, table->waiting * sizeof(table->queue[0]));
        Philosopher *philosopher = &table->philosophers[id];
        philosopher->state = EATING;
        Event(table, "Философ %d: получил вилки %d и %d", id, id, right);
        Event(table, "Философ %d: начал есть, ждал %lld мс", id, NowMs() - philosopher->hungryAt);
        SendReply(table, id);
    }
}

static void JoinWorker(Table *table, const struct sockaddr_in *address, Message message) {
    int id = message.id;
    Philosopher *philosopher = &table->philosophers[id];
    philosopher->address = *address;
    philosopher->state = READY;
    Remember(philosopher, message);
    ++table->registered;
    Event(table, "Философ %d: подключился (%d/%d)", id, table->registered, table->n);
    if (table->registered < table->n) {
        SendReply(table, id);
        return;
    }

    table->startedAt = NowMs();
    Event(table, "Все философы подключились. Начало моделирования");
    for (int i = 0; i < table->n; ++i) StartThinking(table, i);
}

static void Play(Table *table, Message message) {
    int id = message.id;
    Philosopher *philosopher = &table->philosophers[id];
    int right = (id + 1) % table->n;
    if (message.command == HUNGRY && philosopher->state == THINKING) {
        Remember(philosopher, message);
        philosopher->state = WAITING;
        philosopher->hungryAt = philosopher->seenAt;
        table->queue[table->waiting++] = id;
        Event(table, "Философ %d: просит вилки %d и %d", id, id, right);
        GiveForks(table);
        if (philosopher->state == WAITING) SendReply(table, id);
    } else if (message.command == RELEASE && philosopher->state == EATING) {
        Remember(philosopher, message);
        ++philosopher->meals;
        Event(table, "Философ %d: освободил вилки %d и %d, поел %lld раз",
              id, id, right, philosopher->meals);
        if (table->cycles > 0 && philosopher->meals == table->cycles) {
            philosopher->state = DONE;
            ++table->finished;
            Event(table, "Философ %d: выполнил все циклы", id);
            SendReply(table, id);
        } else {
            StartThinking(table, id);
        }
        GiveForks(table);
    }
}

static void ReadPacket(Table *table, const char *final) {
    unsigned char bytes[PACKET_SIZE + 1];
    struct sockaddr_in address;
    socklen_t addressSize = sizeof(address);
    ssize_t size = recvfrom(table->fd, bytes, sizeof(bytes), 0,
                            (struct sockaddr *)&address, &addressSize);
    if (size == 1 && bytes[0] == SUBSCRIBE) {
        if (final) Send(table, &address, final, strlen(final));
        else Subscribe(table, &address);
        return;
    }
    if (size != PACKET_SIZE) return;

    Message message = Decode(bytes);
    int id = message.id;
    if (id >= table->n) return;
    Philosopher *philosopher = &table->philosophers[id];
    if (philosopher->state == OFFLINE) {
        if (!final && message.command == JOIN && message.seq == 0) {
            JoinWorker(table, &address, message);
        }
        return;
    }
    if (!SameAddress(&philosopher->address, &address)) return;

    // Повтор получает актуальный ответ, но не меняет очередь и счётчики.
    if (final && philosopher->state != DONE) {
        SendControl(table, &address, STOP);
    } else if (message.seq == philosopher->seq && message.command == philosopher->request) {
        philosopher->seenAt = NowMs();
        SendReply(table, id);
    } else if (!final && message.seq == philosopher->seq + 1) {
        Play(table, message);
    }
}

static int Limit(Table *table) {
    long long now = NowMs();
    if (!table->startedAt && now - table->openedAt >= REGISTER_MS) {
        Event(table, "Не все философы подключились за %d мс", REGISTER_MS);
        return 5;
    }
    if (table->startedAt && table->timeLimit && now - table->startedAt >= table->timeLimit) {
        Event(table, "Истёк предел времени моделирования (%d мс)", table->timeLimit);
        return table->cycles == 0 ? 0 : 5;
    }
    if (table->waiting > 0) {
        int id = table->queue[0];
        long long wait = now - table->philosophers[id].hungryAt;
        if (wait >= table->maxWait) {
            Event(table, "Философ %d: превысил предел ожидания вилок (%lld мс)", id, wait);
            return 5;
        }
    }
    for (int id = 0; id < table->n; ++id) {
        const Philosopher *philosopher = &table->philosophers[id];
        if (philosopher->state != OFFLINE && philosopher->state != DONE &&
            now - philosopher->seenAt >= PEER_TIMEOUT_MS) {
            Event(table, "Философ %d: перестал отвечать", id);
            return 5;
        }
    }
    return -1;
}

static int Run(Table *table) {
    table->openedAt = NowMs();
    struct pollfd socket = {table->fd, POLLIN, 0};
    while (!stopped && table->finished < table->n) {
        int ready = poll(&socket, 1, 25);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 1;
        }
        if (stopped) break;
        int result = Limit(table);
        if (result >= 0) return result;
        if (ready > 0) ReadPacket(table, NULL);
    }
    return stopped ? 128 + stopped : 0;
}

static void Finish(Table *table, int result) {
    long long meals = 0;
    for (int i = 0; i < table->n; ++i) meals += table->philosophers[i].meals;

    // Итог и признак остановки отправляем в одной датаграмме.
    char final[320] = {STOP};
    snprintf(final + 1, sizeof(final) - 1,
             "[%6lld мс] Итог: завершили %d/%d, всего приёмов пищи %lld, код %d\n",
             Elapsed(table), table->finished, table->n, meals, result);
    dprintf(1, "%s", final + 1);
    Broadcast(table, final);
    for (int i = 0; i < table->n; ++i) {
        const Philosopher *philosopher = &table->philosophers[i];
        if (philosopher->state != OFFLINE && philosopher->state != DONE) {
            SendControl(table, &philosopher->address, STOP);
        }
    }

    // Даём повторить последний запрос, если UDP потерял ответ FINISH.
    long long deadline = NowMs() + DRAIN_MS;
    struct pollfd socket = {table->fd, POLLIN, 0};
    long long remaining;
    while ((remaining = deadline - NowMs()) > 0) {
        int ready = poll(&socket, 1, (int)remaining);
        if (ready > 0) ReadPacket(table, final);
        else if (ready == 0 || errno != EINTR) break;
    }
}

static void Help(const char *program) {
    dprintf(1, "Использование: %s IP PORT [-n N] [-c N] [-s fifo] [-w MS] [-T MS]\n",
            program);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "-h") == 0) {
        Help(argv[0]);
        return 0;
    }
    if (argc < 3) {
        Help(argv[0]);
        return 2;
    }
    Table table = {.n = 5, .cycles = 3, .maxWait = 2000};
    int option, valid = 1;
    optind = 3;
    while ((option = getopt(argc, argv, "n:c:s:w:T:")) != -1) {
        uint64_t value = 0;
        switch (option) {
            case 'n':
                valid = Number(optarg, MAX_PHILOSOPHERS, &value) && value >= 2;
                table.n = (int)value;
                break;
            case 'c':
                valid = Number(optarg, INT_MAX, &value);
                table.cycles = (int)value;
                break;
            case 's':
                valid = strcmp(optarg, "fifo") == 0;
                break;
            case 'w':
                valid = Number(optarg, MAX_TIME_MS, &value) && value > 0;
                table.maxWait = (int)value;
                break;
            case 'T':
                valid = Number(optarg, MAX_TIME_MS, &value);
                table.timeLimit = (int)value;
                break;
            default:
                valid = 0;
                break;
        }
        if (!valid) break;
    }
    if (!valid || optind != argc) {
        Help(argv[0]);
        return 2;
    }

    struct sigaction action = {.sa_handler = Stop};
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

    table.fd = BindSocket(argv[1], argv[2]);
    if (table.fd < 0) {
        perror("bind");
        return 1;
    }

    dprintf(1, "Стол готов: %s:%s, ждём %d философов\n", argv[1], argv[2], table.n);
    int result = Run(&table);
    if (stopped) Event(&table, "Остановка по сигналу %d", (int)stopped);
    Finish(&table, result);
    close(table.fd);
    return result;
}
