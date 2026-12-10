#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

enum {
    MAX_CLIENTS = 64,
    NICK_LIMIT = 20,
    LINE_LIMIT = 1024,
    OUTPUT_LIMIT = 32768,
    MESSAGE_SIZE = LINE_LIMIT + NICK_LIMIT + sizeof("[YYYY-MM-DD HH:MM:SS] FROM : \n")
};

/* Состояние одного подключения между проходами цикла событий. */
struct client {
    int fd; /* файловый дескриптор */
    bool finishing; /* Прекратить чтение и дождаться опустошения выходной очереди. */
    bool dropped; /* Закрыть сокет при очистке, даже если в очереди есть данные. */
    char nick[NICK_LIMIT + 1]; /* Пустая строка до регистрации и после уведомления об уходе. */
    char input[LINE_LIMIT + 2]; /* Место для содержимого строки, возможного CR и '\0'. */
    size_t input_size;
    /* Неотправленные байты лежат в диапазоне [output_start, output_end). */
    char output[OUTPUT_LIMIT];
    size_t output_start;
    size_t output_end;
};

static struct client clients[MAX_CLIENTS];
static volatile sig_atomic_t stopping;

/* Обработчик SIGINT и SIGTERM передаёт остановку основному циклу через флаг. */
static void stop_server(int signal_number) {
    /* Для SIGINT и SIGTERM действие одинаковое, поэтому номер сигнала не нужен. */
    (void)signal_number;
    /* sig_atomic_t позволяет записать флаг из обработчика без частичной записи. */
    stopping = 1;
}

/* Игнорирует SIGPIPE и назначает обработчик сигналов остановки сервера. */
static int install_signals(void) {
    /* Ошибку записи в закрытый сокет обработает write_client(). */
    struct sigaction action = {.sa_handler = SIG_IGN};
    /* Во время обработчика дополнительные сигналы из sa_mask блокировать не нужно. */
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGPIPE, &action, NULL) < 0) {
        return -1;
    }
    action.sa_handler = stop_server;
    if (sigaction(SIGTERM, &action, NULL) < 0) {
        return -1;
    }
    /* Результат последней установки равен 0 при успехе и -1 при ошибке. */
    return sigaction(SIGINT, &action, NULL);
}

/* Отделяет сервер от терминала двойным fork() и выводит PID демона. */
static void detach(void) {
    /* fork() возвращает PID потомка в родителе, 0 в потомке и -1 при ошибке. */
    pid_t child = fork();
    if (child < 0) {
        syslog(LOG_ERR, "fork: %s", strerror(errno));
        exit(EXIT_FAILURE);
    }
    if (child > 0) {
        /* Исходный процесс возвращает оболочке итог настройки от первого потомка. */
        int status;
        pid_t result;
        /* Повторяем ожидание, если waitpid() был прерван сигналом. */
        do {
            result = waitpid(child, &status, 0);
        } while (result < 0 && errno == EINTR);
        exit(result == child && WIFEXITED(status) ? WEXITSTATUS(status) : EXIT_FAILURE);
    }

    /* Маска запрещает запись группе и любые права остальным при создании файлов. */
    umask(027);
    /* Первый потомок создаёт новую сессию и покидает каталог запуска. */
    if (setsid() < 0 || chdir("/") < 0) {
        syslog(LOG_ERR, "daemon setup: %s", strerror(errno));
        _exit(EXIT_FAILURE);
    }

    /* Сохраняем исходный stdout для PID перед перенаправлением потоков. */
    int output = fcntl(STDOUT_FILENO, F_DUPFD, STDERR_FILENO + 1);
    if (output < 0) {
        syslog(LOG_ERR, "save standard output: %s", strerror(errno));
        _exit(EXIT_FAILURE);
    }
    /* dup2() направляет стандартный ввод, вывод и ошибки демона в /dev/null. */
    int null_fd = open("/dev/null", O_RDWR);
    if (null_fd < 0 || dup2(null_fd, STDIN_FILENO) < 0 ||
        dup2(null_fd, STDOUT_FILENO) < 0 || dup2(null_fd, STDERR_FILENO) < 0) {
        syslog(LOG_ERR, "redirect standard streams: %s", strerror(errno));
        _exit(EXIT_FAILURE);
    }
    if (null_fd > STDERR_FILENO) {
        close(null_fd);
    }

    /* После второго fork() демон уже не лидер сессии. */
    child = fork();
    if (child < 0) {
        syslog(LOG_ERR, "detach: fork: %s", strerror(errno));
        _exit(EXIT_FAILURE);
    }
    if (child > 0) {
        /* Родитель второго fork() сообщает оболочке PID процесса, который будет обслуживать чат. */
        if (dprintf(output, "%jd\n", (intmax_t)child) < 0) {
            syslog(LOG_ERR, "write daemon PID: %s", strerror(errno));
            kill(child, SIGTERM);
            _exit(EXIT_FAILURE);
        }
        _exit(EXIT_SUCCESS);
    }
    /* Только окончательный демон доходит до этой строки и возвращается в main(). */
    close(output);
    openlog("chatd", LOG_PID, LOG_DAEMON);
}

/* Добавляет O_NONBLOCK с сохранением остальных флагов состояния сокета. */
static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* Распознаёт EAGAIN и EWOULDBLOCK после неудачной неблокирующей операции. */
static bool would_block(void) {
    /* errno проверяется после результата -1. Любой из этих кодов допускает повтор позже. */
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

/* Копирует строку в очередь клиента. При переполнении помечает его на отключение. */
static bool queue_text(struct client *client, const char *text) {
    if (client->dropped) {
        return false;
    }

    /* Для передачи нужны байты текста до '\0'. Уже отправленный префикс занимает
       позиции до output_start и при необходимости может быть освобождён сдвигом. */
    size_t length = strlen(text);
    size_t pending = client->output_end - client->output_start;
    if (length > sizeof(client->output) - pending) {
        syslog(LOG_WARNING, "client fd %d: output queue full", client->fd);
        client->dropped = true;
        return false;
    }
    if (length > sizeof(client->output) - client->output_end) {
        /* Суммарного места хватает. Переносим остаток из хвоста в начало. */
        /* Области памяти могут пересекаться, поэтому здесь нужен memmove(). */
        memmove(client->output, client->output + client->output_start, pending);
        client->output_start = 0;
        client->output_end = pending;
    }
    /* Храним копию, даже если вызывающая функция сформировала текст в локальном массиве. */
    memcpy(client->output + client->output_end, text, length);
    client->output_end += length;
    return true;
}

/* Определяет, можно ли включить клиента в список участников и адресовать ему сообщения. */
static bool online(const struct client *client) {
    /* Открытое соединение участвует в чате, если есть ник и закрытие ещё не началось. */
    return client->fd >= 0 && !client->finishing && !client->dropped && client->nick[0];
}

/* Добавляет готовую строку в отдельную очередь каждого активного участника. */
static void queue_all(const char *text) {
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        if (online(&clients[i])) {
            queue_text(&clients[i], text);
        }
    }
}

/* Ищет соединение, за которым закреплён ник до оповещения об уходе. */
static struct client *find_nick(const char *nick) {
    /* strcmp() возвращает 0 при совпадении с учётом регистра. */
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd >= 0 && strcmp(nick, clients[i].nick) == 0) {
            return &clients[i];
        }
    }
    return NULL;
}

/* Проверяет длину ника и принадлежность каждого символа разрешённому набору. */
static bool valid_nick(const char *nick) {
    const char allowed[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    size_t length = strlen(nick);
    /* strspn() считает допустимые байты с начала строки. Совпадение с length
       означает, что проверку прошла вся строка. */
    return length > 0 && length <= NICK_LIMIT && strspn(nick, allowed) == length;
}

/* Проверяет новый ник и сохраняет его в состоянии того же соединения. */
static void set_nick(struct client *client, const char *nick) {
    if (!valid_nick(nick)) {
        queue_text(client, "ERR use 1-20 characters from A-Z, a-z, 0-9, _ or -\n");
        return;
    }

    struct client *owner = find_nick(nick);
    if (owner == client) {
        queue_text(client, "OK nickname unchanged\n");
        return;
    }
    if (owner != NULL) {
        queue_text(client, "ERR nickname in use\n");
        return;
    }

    /* valid_nick() уже проверила длину, поэтому ник и '\0' помещаются в массив. */
    const char *prefix = client->nick[0] ? "OK nickname changed to" : "OK welcome";
    strcpy(client->nick, nick);
    char reply[NICK_LIMIT + sizeof("OK nickname changed to \n")];
    snprintf(reply, sizeof(reply), "%s %s\n", prefix, nick);
    queue_text(client, reply);
}

/* Собирает ответ WHO из ников активных участников в порядке ячеек массива. */
static void list_clients(struct client *client) {
    /* Резервируем место для WHO, LF, '\0' и одного пробела с ником на участника. */
    char reply[sizeof("WHO\n") + MAX_CLIENTS * (NICK_LIMIT + 1)] = "WHO";
    size_t used = strlen(reply);
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        if (online(&clients[i])) {
            const char *nick = clients[i].nick;
            reply[used++] = ' ';
            size_t length = strlen(nick);
            memcpy(reply + used, nick, length);
            used += length;
        }
    }
    /* used указывает на следующую свободную позицию после последнего имени. */
    reply[used++] = '\n';
    reply[used] = '\0';
    queue_text(client, reply);
}

/* Форматирует сообщение с локальным временем сервера на момент обработки команды. */
static void format_message(char *message, size_t capacity, const char *kind,
                           const struct client *sender, const char *text) {
    char timestamp[sizeof("YYYY-MM-DD HH:MM:SS")];
    time_t now = time(NULL);
    struct tm local_time;
    if (now == (time_t)-1 || localtime_r(&now, &local_time) == NULL ||
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local_time) == 0) {
        strcpy(timestamp, "time unavailable");
    }
    snprintf(message, capacity, "[%s] %s %s: %s\n", timestamp, kind, sender->nick, text);
}

/* Разбирает аргументы /msg, ищет адресата и ставит личное сообщение в его очередь. */
static void send_private(struct client *sender, char *args) {
    /* args указывает на часть строки после команды /msg и первого пробела. */
    char *text = strchr(args, ' ');
    /* Проверяем разделитель, непустой ник и наличие текста после пробелов и табуляций. */
    if (text == NULL || text == args || text[strspn(text, " \t")] == '\0') {
        queue_text(sender, "ERR usage: /msg NAME TEXT\n");
        return;
    }
    /* Заменяем первый пробел на '\0', разделяя ник и текст в одном буфере. */
    *text++ = '\0';
    struct client *recipient = find_nick(args);
    if (recipient == NULL || !online(recipient)) {
        queue_text(sender, "ERR no such participant\n");
        return;
    }

    /* Имя отправителя берётся из состояния соединения. Пользователь вводит адресата и текст. */
    char message[MESSAGE_SIZE];
    format_message(message, sizeof(message), "FROM", sender, text);
    if (queue_text(recipient, message)) {
        /* Подтверждение относится к постановке в очередь адресата. */
        queue_text(sender, "OK private message queued\n");
    } else {
        queue_text(sender, "ERR participant unavailable\n");
    }
}

/* Ставит копию общего сообщения в очередь каждого активного участника, включая автора. */
static void broadcast(const struct client *sender, const char *text) {
    /* Формируем строку один раз. У каждого получателя своя копия и своя позиция отправки. */
    char message[MESSAGE_SIZE];
    format_message(message, sizeof(message), "ALL", sender, text);
    queue_all(message);
}

/* Проверяет законченную строку и выбирает обработчик команды или рассылку. */
static void handle_line(struct client *client) {
    char *line = client->input;
    /* Проверяем все входные байты, включая возможный ноль внутри строки. */
    for (size_t i = 0; i < client->input_size; i++) {
        /* unsigned char сохраняет значения 128–255, чтобы не принять байты UTF-8 за управляющие. */
        unsigned char byte = (unsigned char)line[i];
        if ((byte < 32 && byte != '\t') || byte == 127) {
            queue_text(client, "ERR control characters in input\n");
            return;
        }
    }
    /* Если после начальных пробелов и табуляций сразу конец строки, команду игнорируем. */
    if (line[strspn(line, " \t")] == '\0') {
        return;
    }

    /* /quit и /nick доступны до регистрации. */
    if (strcmp(line, "/quit") == 0) {
        queue_text(client, "BYE\n");
        client->finishing = true;
    } else if (strncmp(line, "/nick ", 6) == 0) {
        /* Смещение 6 пропускает команду /nick вместе с разделителем. */
        set_nick(client, line + 6);
    } else if (!client->nick[0]) {
        queue_text(client, "ERR register with /nick NAME\n");
    } else if (strcmp(line, "/who") == 0) {
        list_clients(client);
    } else if (strncmp(line, "/msg ", 5) == 0) {
        /* Смещение 5 оставляет обработчику имя получателя и текст сообщения. */
        send_private(client, line + 5);
    } else if (strncmp(line, "/all", 4) == 0 && (line[4] == ' ' || line[4] == '\0')) {
        const char *text = line + 4;
        text += strspn(text, " \t");
        if (*text == '\0') {
            queue_text(client, "ERR usage: /all TEXT\n");
        } else {
            broadcast(client, text);
        }
    } else if (line[0] == '/') {
        queue_text(client, "ERR unknown command (use /nick NAME, /who, /all TEXT, /msg NAME TEXT or /quit)\n");
    } else {
        broadcast(client, line);
    }
}

/* При превышении лимита готовит сообщение об ошибке и прекращает чтение клиента. */
static void long_line(struct client *client) {
    /* Причина попадает в системный журнал, а клиент получает ответ через свою очередь. */
    syslog(LOG_WARNING, "client fd %d: input line too long", client->fd);
    queue_text(client, "ERR line exceeds 1024 bytes\n");
    client->finishing = true;
}

/* Читает порцию TCP-потока, разбирает полные строки и сохраняет незаконченный хвост. */
static void read_client(struct client *client) {
    /* buffer живёт только до выхода из функции, а client->input хранится между чтениями. */
    char buffer[4096];
    ssize_t count = recv(client->fd, buffer, sizeof(buffer), 0);
    if (count < 0) {
        /* После сигнала или временной нехватки данных возвращаемся к select(). */
        if (errno != EINTR && !would_block()) {
            syslog(LOG_WARNING, "client fd %d: recv: %s", client->fd, strerror(errno));
            client->dropped = true;
        }
        return;
    }
    if (count == 0) {
        /* Входной поток завершён. Выходная очередь ещё может содержать ответы. */
        client->finishing = true;
        return;
    }

    /* Один recv() может вернуть часть команды или несколько строк подряд.
       Например, после "/ni" и "ck bob\n/who\n" обработаются /nick bob и /who. */
    for (ssize_t i = 0; i < count && !client->finishing && !client->dropped; i++) {
        char byte = buffer[i];
        if (byte == '\n') {
            /* Удаляем CR перед LF, чтобы поддерживать оба варианта конца строки. */
            if (client->input_size > 0 && client->input[client->input_size - 1] == '\r') {
                client->input_size--;
            }
            if (client->input_size > LINE_LIMIT) {
                long_line(client);
                return;
            }
            /* LF завершает строку протокола. '\0' нужен строковым функциям C. */
            client->input[client->input_size] = '\0';
            handle_line(client);
            client->input_size = 0;
        } else if (client->input_size == LINE_LIMIT + 1) {
            /* Дополнительный накопленный байт допустим только как CR перед LF. */
            long_line(client);
        } else {
            client->input[client->input_size++] = byte;
        }
    }
}

/* Пытается передать очередь в сокет и оставляет непринятый остаток на следующий проход. */
static void write_client(struct client *client) {
    /* Передаём диапазон [output_start, output_end). Если ядро приняло 40 из 100 байт,
       следующая попытка начнётся на 40 байт дальше. При временной ошибке границы прежние. */
    ssize_t count = send(client->fd, client->output + client->output_start,
                         client->output_end - client->output_start, 0);
    if (count > 0) {
        /* Пропускаем только те байты, которые send() передал ядру. */
        client->output_start += (size_t)count;
        if (client->output_start == client->output_end) {
            /* Очередь пуста. Следующую строку можно положить с начала массива. */
            client->output_start = 0;
            client->output_end = 0;
        }
    } else if (count == 0 || (errno != EINTR && !would_block())) {
        /* Нулевой результат и фатальная ошибка ведут к закрытию при очистке. */
        syslog(LOG_WARNING, "client fd %d: send: %s", client->fd,
               count == 0 ? "no progress" : strerror(errno));
        client->dropped = true;
    }
}

/* Принимает одно подключение */
static void accept_client(int listener) {
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) {
        if (errno != EINTR && !would_block()) {
            syslog(LOG_WARNING, "accept: %s", strerror(errno));
        }
        return;
    }
    if (fd >= FD_SETSIZE || set_nonblocking(fd) < 0) {
        syslog(LOG_WARNING, "reject client fd %d: %s", fd,
               fd >= FD_SETSIZE ? "descriptor exceeds select limit" : strerror(errno));
        close(fd);
        return;
    }

    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        struct client *client = &clients[i];
        if (client->fd < 0) {
            client->fd = fd;
            client->finishing = false;
            client->dropped = false;
            client->nick[0] = '\0';
            client->input_size = 0;
            client->output_start = 0;
            client->output_end = 0;
            queue_text(client, "CHAT register with /nick NAME\n");
            return;
        }
    }
    syslog(LOG_WARNING, "reject client: limit of %d connections reached", MAX_CLIENTS);
    close(fd);
}

/* Оповещает участников об уходе и закрывает сокеты, готовые к освобождению. */
static void cleanup_clients(void) {
    bool announced;
    do {
        announced = false;
        for (size_t i = 0; i < MAX_CLIENTS; i++) {
            struct client *client = &clients[i];
            if (client->fd < 0 || (!client->dropped && !client->finishing)) {
                continue;
            }
            if (client->nick[0]) {
                char notice[NICK_LIMIT + sizeof("LEFT \n")];
                snprintf(notice, sizeof(notice), "LEFT %s\n", client->nick);
                /* Очищаем ник, чтобы оповестить об уходе только один раз. */
                client->nick[0] = '\0';
                queue_all(notice);
                announced = true;
            }
            /* После /quit ждём пустой очереди. При dropped остаток отбрасывается. */
            if (client->dropped || client->output_start == client->output_end) {
                close(client->fd);
                client->fd = -1;
            }
        }
        /* Оповещение могло переполнить очередь клиента из уже просмотренной ячейки. */
    } while (announced);
}

/* Обслуживает все сокеты в одном цикле событий и закрывает клиентские сокеты при выходе. */
static int serve(int listener) {
    /* Статический массив изначально нулевой, а признак свободной ячейки у нас -1. */
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = -1;
    }

    int status = EXIT_SUCCESS;
    while (!stopping) {
        /* select() меняет множества, поэтому каждый проход строит их заново. */
        fd_set readers, writers;
        FD_ZERO(&readers);
        FD_ZERO(&writers);
        /* Для слушающего сокета готовность к чтению означает возможность вызвать accept(). */
        FD_SET(listener, &readers);
        int max_fd = listener;

        for (size_t i = 0; i < MAX_CLIENTS; i++) {
            const struct client *client = &clients[i];
            if (client->fd < 0) {
                continue;
            }
            /* При finishing перестаём следить за чтением и сохраняем наблюдение за очередью записи. */
            if (!client->finishing) {
                FD_SET(client->fd, &readers);
            }
            /* Следим за записью только при наличии работы для этого сокета. */
            if (client->output_start < client->output_end) {
                FD_SET(client->fd, &writers);
            }
            if (client->fd > max_fd) {
                max_fd = client->fd;
            }
        }

        /* Тайм-аут даёт снова проверить stopping, если сигнал пришёл перед select(). */
        struct timeval timeout = {.tv_sec = 1};
        int ready = select(max_fd + 1, &readers, &writers, NULL, &timeout);
        if (ready < 0 && errno != EINTR) {
            syslog(LOG_ERR, "select: %s", strerror(errno));
            status = EXIT_FAILURE;
            break;
        }
        /* При тайм-ауте, EINTR или остановке начинаем с повторной проверки условия цикла. */
        if (ready <= 0 || stopping) {
            continue;
        }

        for (size_t i = 0; i < MAX_CLIENTS; i++) {
            struct client *client = &clients[i];
            if (client->fd < 0 || client->dropped) {
                continue;
            }
            if (FD_ISSET(client->fd, &writers)) {
                write_client(client);
            }
            if (!client->dropped && FD_ISSET(client->fd, &readers)) {
                read_client(client);
            }
        }

        /* Рассылка могла пометить на отключение клиента, которого уже обработали. */
        cleanup_clients();
        if (FD_ISSET(listener, &readers)) {
            /* Принимаем после очистки, чтобы можно было сразу занять освобождённую ячейку. */
            accept_client(listener);
        }
    }

    /* При остановке сервера закрываются и те клиенты, у которых оставались данные в очереди. */
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd >= 0) {
            close(clients[i].fd);
        }
    }
    return status;
}

/* Настраивает адрес, слушающий сокет и сигналы, запускает сервер и освобождает ресурсы. */
int main(int argc, char **argv) {
    const char *address = "127.0.0.1";
    const char *port_text = "3425";
    bool foreground = false;
    int option;
    while ((option = getopt(argc, argv, "fa:p:")) != -1) {
        switch (option) {
            case 'f': foreground = true; break;
            case 'a': address = optarg; break;
            case 'p': port_text = optarg; break;
            default: return EXIT_FAILURE;
        }
    }

    /* Преобразуем адрес и порт из аргументов в структуру для bind(). */
    char *end;
    long port = strtol(port_text, &end, 10);
    struct sockaddr_in local = {.sin_family = AF_INET};
    if (optind != argc || *end != '\0' || port < 1 || port > 65535 ||
        inet_pton(AF_INET, address, &local.sin_addr) != 1) {
        fprintf(stderr, "Usage: %s [-f] [-a IPv4] [-p PORT]\n", argv[0]);
        return EXIT_FAILURE;
    }
    /* htons() переводит проверенный 16-битный порт в сетевой порядок байтов. */
    local.sin_port = htons((uint16_t)port);
    openlog("chatd", LOG_PID | LOG_PERROR, LOG_DAEMON);

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (!foreground && listener >= 0 && listener <= STDERR_FILENO) {
        int original = listener;
        listener = fcntl(original, F_DUPFD, STDERR_FILENO + 1);
        if (listener < 0) {
            syslog(LOG_ERR, "move listener away from standard streams: %s", strerror(errno));
            return EXIT_FAILURE;
        }
        close(original);
    }
    /* Открываем порт до ухода в фон, чтобы сообщить оболочке об ошибке запуска. */
    int reuse_address = 1;
    if (listener < 0 || listener >= FD_SETSIZE || set_nonblocking(listener) < 0 ||
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address)) < 0 ||
        bind(listener, (struct sockaddr *)&local, sizeof(local)) < 0 ||
        listen(listener, MAX_CLIENTS) < 0) {
        syslog(LOG_ERR, "listen on %s:%ld: %s", address, port,
               listener >= FD_SETSIZE ? "descriptor exceeds select limit" : strerror(errno));
        return EXIT_FAILURE;
    }
    if (install_signals() < 0) {
        syslog(LOG_ERR, "sigaction: %s", strerror(errno));
        return EXIT_FAILURE;
    }
    if (!foreground) {
        detach();
    }

    syslog(LOG_INFO, "listening on %s:%ld", address, port);
    int status = serve(listener);
    close(listener);
    syslog(LOG_INFO, "stopped");
    closelog();
    return status;
}
