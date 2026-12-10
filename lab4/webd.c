#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <syslog.h>
#include <unistd.h>

// При отрицательном результате пишет причину ошибки в syslog и завершает процесс
static int checked(int result, const char *operation) {
    if (result < 0) {
        syslog(LOG_ERR, "%s: %s", operation, strerror(errno));
        exit(EXIT_FAILURE);
    }
    return result;
}

// Родитель завершается, потомок создаёт новую сессию и печатает PID демона
static void detach(void) {
    int null_fd = checked(open("/dev/null", O_RDWR), "open /dev/null");
    if (checked(fork(), "fork") > 0)
        exit(EXIT_SUCCESS); // Исходный процесс возвращает управление оболочке
    checked(setsid(), "setsid"); // Потомок отделяется от управляющего терминала
    checked(chdir("/"), "chdir"); // Корень сайта уже открыт и доступен по дескриптору
    checked(dprintf(STDOUT_FILENO, "%jd\n", (intmax_t)getpid()), "stdout");
    for (int fd = 0; fd <= STDERR_FILENO; ++fd)
        checked(dup2(null_fd, fd), "dup2"); // Перенаправляет stdin, stdout и stderr
    if (null_fd > STDERR_FILENO)
        close(null_fd);
}

static const char bad_request[] = "400 Bad Request";
static const char upload_prefix[] = ".webd-put-";

enum method { METHOD_GET, METHOD_HEAD, METHOD_PUT, METHOD_UNKNOWN };

struct http_request {
    enum method method;
    char *path;
    uintmax_t length;
    int expect_continue;
};

// Читает HTTP-заголовки из TCP. NULL означает успех, "" означает EOF без запроса
static const char *read_request(int client, char *request, size_t limit,
                                const char **body, size_t *body_size) {
    for (size_t used = 0; used < limit;) {
        ssize_t count = recv(client, request + used, limit - used, 0);
        if (count < 0 && errno == EINTR)
            continue; // Сигнал прервал recv(), данные можно дочитать
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return "408 Request Timeout";
        if (count <= 0) {
            checked((int)count, "recv");
            return used ? bad_request : "";
        }
        char *start = request + (used > 3 ? used - 3 : 0); // Ищем и на стыке порций
        used += (size_t)count;
        request[used] = '\0'; // Временная граница для строкового поиска
        char *end = strstr(start, "\r\n\r\n");
        if (end) {
            *body = end + 4;
            *body_size = (size_t)(request + used - *body);
            end[2] = '\0'; // Завершаем заголовки, сохраняя уже прочитанное тело
            return NULL;
        }
        if (start + strlen(start) != request + used)
            return bad_request; // В заголовках встретился нулевой байт
    }
    return "431 Request Header Fields Too Large";
}

// Разбирает первую строку, проверяет Host и превращает URL в файловый путь
static const char *parse_request(char *request, struct http_request *parsed) {
    char *line = strstr(request, "\r\n");
    *line = '\0'; // Отделяем метод, цель запроса и версию от заголовков
    char *save; // Позиция разбора для следующего вызова strtok_r()
    char *method = strtok_r(request, " ", &save);
    char *path = strtok_r(NULL, " ", &save);
    const char *version = strtok_r(NULL, " ", &save);
    if (method && !strcmp(method, "HEAD"))
        parsed->method = METHOD_HEAD;
    else if (method && !strcmp(method, "GET"))
        parsed->method = METHOD_GET;
    else if (method && !strcmp(method, "PUT"))
        parsed->method = METHOD_PUT;
    if (!method || !path || *path != '/' || !version || strtok_r(NULL, " ", &save))
        return bad_request;
    int http11 = !strcmp(version, "HTTP/1.1"), host = 0, has_length = 0, transfer_encoding = 0;
    if (!http11 && strcmp(version, "HTTP/1.0"))
        return bad_request;
    for (line += 2; *line;) {
        char *end = strstr(line, "\r\n");
        if (!strncasecmp(line, "Host:", 5) && (host++ || line + 5 + strspn(line + 5, " \t") == end))
            return bad_request;
        if (parsed->method == METHOD_PUT) {
            if (!strncasecmp(line, "Content-Length:", 15)) {
                char *value = line + 15;
                value += strspn(value, " \t");
                char *number_end = value + strspn(value, "0123456789");
                if (has_length || number_end == value || number_end + strspn(number_end, " \t") != end)
                    return bad_request;
                errno = 0;
                parsed->length = strtoumax(value, NULL, 10);
                if (errno == ERANGE)
                    return bad_request;
                has_length = 1;
            } else if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
                transfer_encoding = 1;
            } else if (!strncasecmp(line, "Expect:", 7)) {
                const char *value = line + 7;
                value += strspn(value, " \t");
                const size_t length = sizeof("100-continue") - 1;
                if (!http11 || (size_t)(end - value) < length || strncasecmp(value, "100-continue", length) ||
                    value + length + strspn(value + length, " \t") != end)
                    return "417 Expectation Failed";
                parsed->expect_continue = 1;
            } else if (!strncasecmp(line, "Content-Range:", 14)) {
                return bad_request;
            }
        }
        line = end + 2; // Пропускаем \r\n в конце заголовка
    }
    if (http11 && !host)
        return bad_request;
    parsed->path = path + 1; // Пропускаем начальный '/', чтобы путь стал относительным
    char *output = parsed->path;
    for (char *input = output; *input && *input != '?'; ++input) {
        unsigned char byte = (unsigned char)*input;
        if (byte == '%') {
            if (!isxdigit((unsigned char)input[1]) || !isxdigit((unsigned char)input[2]))
                return bad_request;
            char hex[] = {input[1], input[2], '\0'}; // Две цифры из %XX
            byte = (unsigned char)strtol(hex, NULL, 16);
            input += 2;
        } else if (byte == '#') {
            return bad_request;
        }
        if (byte < ' ' || byte == 127 || byte == '\\')
            return bad_request;
        *output++ = (char)byte;
    }
    *output = '\0';
    if (parsed->method == METHOD_UNKNOWN)
        return "405 Method Not Allowed";
    if (parsed->method == METHOD_PUT) {
        if (transfer_encoding)
            return has_length ? bad_request : "501 Not Implemented";
        if (!has_length)
            return "411 Length Required";
    }
    return NULL;
}

// Нормализует путь URL после декодирования, сохраняя границу корня сайта
static int normalize_path(char *path) {
    char *output = path;
    for (char *input = path; *input;) {
        size_t length = strcspn(input, "/");
        char *next = input + length;
        if (*next)
            ++next;
        if (length == 2 && !memcmp(input, "..", 2)) {
            if (output == path)
                return -1;
            while (output > path && output[-1] != '/')
                --output;
            if (output > path)
                --output;
        } else if (length && (length != 1 || *input != '.')) {
            if (output != path)
                *output++ = '/';
            memmove(output, input, length);
            output += length;
        }
        input = next;
    }
    *output = '\0';
    return 0;
}

// Открывает родительский каталог и оставляет в path последний компонент пути
static int open_parent(int root, char **path) {
    int directory = dup(root);
    while (directory >= 0) {
        char *name = *path;
        char *rest = strchr(name, '/');
        if (!strncmp(name, upload_prefix, sizeof(upload_prefix) - 1)) {
            close(directory);
            errno = EACCES;
            return -1;
        }
        if (!rest)
            return directory;
        char component[NAME_MAX + 1];
        size_t length = (size_t)(rest - name);
        if (length >= sizeof(component)) {
            close(directory);
            errno = ENAMETOOLONG;
            return -1;
        }
        memcpy(component, name, length);
        component[length] = '\0';
        int next = openat(directory, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        int saved = errno;
        close(directory);
        errno = saved;
        directory = next;
        *path = rest + 1;
    }
    return -1;
}

static int write_all(int fd, const char *data, size_t size) {
    while (size) {
        ssize_t count = write(fd, data, size);
        if (count < 0 && errno == EINTR)
            continue;
        if (count == 0)
            errno = EIO;
        if (count <= 0)
            return -1;
        data += count;
        size -= (size_t)count;
    }
    return 0;
}

static const char *put_error(const char *operation) {
    int reason = errno;
    if (reason == EACCES || reason == EPERM || reason == ELOOP || reason == EROFS)
        return "403 Forbidden";
    if (reason == ENOENT || reason == ENOTDIR || reason == EISDIR)
        return "409 Conflict";
    syslog(LOG_ERR, "PUT %s: %s", operation, strerror(reason));
    return "500 Internal Server Error";
}

// Записывает уже полученные байты, затем дочитывает тело до Content-Length
static const char *read_body(int client, int file, const char *body, size_t buffered,
                            uintmax_t length) {
    if (buffered > length)
        buffered = (size_t)length;
    if (write_all(file, body, buffered) < 0)
        return put_error("write");
    for (length -= buffered; length;) {
        char buffer[16384];
        size_t wanted = length < sizeof(buffer) ? (size_t)length : sizeof(buffer);
        ssize_t count = recv(client, buffer, wanted, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return "408 Request Timeout";
        if (count < 0) {
            syslog(LOG_WARNING, "PUT recv: %s", strerror(errno));
            return bad_request;
        }
        if (count == 0)
            return bad_request;
        if (write_all(file, buffer, (size_t)count) < 0)
            return put_error("write");
        length -= (size_t)count;
    }
    return NULL;
}

// Публикует только полностью записанный файл, чтобы GET не видел неполную загрузку
static const char *put_file(int client, int directory, const struct http_request *request,
                            const char *body, size_t buffered, const char **status) {
    char temporary[64];
    snprintf(temporary, sizeof(temporary), "%s%jd", upload_prefix, (intmax_t)getpid());
    int file = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (file < 0)
        return put_error("open temporary file");

    const char *error = NULL;
    const char continue_reply[] = "HTTP/1.1 100 Continue\r\n\r\n";
    if (request->expect_continue && buffered < request->length &&
        write_all(client, continue_reply, sizeof(continue_reply) - 1) < 0) {
        syslog(LOG_WARNING, "PUT 100 Continue: %s", strerror(errno));
        error = bad_request;
    }
    if (!error)
        error = read_body(client, file, body, buffered, request->length);
    if (close(file) < 0 && !error)
        error = put_error("close temporary file");

    if (!error) {
        const char *path = request->path;
        struct stat info;
        if (linkat(directory, temporary, directory, path, 0) == 0)
            *status = "201 Created";
        else if (errno != EEXIST)
            error = put_error("create destination");
        else if (fstatat(directory, path, &info, AT_SYMLINK_NOFOLLOW) < 0)
            error = put_error("stat destination");
        else if (S_ISLNK(info.st_mode))
            error = "403 Forbidden";
        else if (!S_ISREG(info.st_mode))
            error = "409 Conflict";
        else if (renameat(directory, temporary, directory, path) < 0)
            error = put_error("replace destination");
        else
            *status = "204 No Content";
    }
    if (unlinkat(directory, temporary, 0) < 0 && errno != ENOENT)
        syslog(LOG_ERR, "PUT remove temporary file: %s", strerror(errno));
    return error;
}

// Пары «расширение, MIME-тип». Для незнакомого расширения используется двоичный тип
static const char *content_type(const char *path) {
    static const char *const types[] = {".txt",  "text/plain; charset=utf-8",
                                        ".css",  "text/css; charset=utf-8",
                                        ".pdf",  "application/pdf",
                                        ".png",  "image/png",
                                        ".jpg",  "image/jpeg",
                                        ".jpeg", "image/jpeg",
                                        ".gif",  "image/gif",
                                        ".svg",  "image/svg+xml",
                                        ".ico",  "image/x-icon"};
    const char *suffix = strrchr(path, '.');
    for (size_t i = 0; suffix && i < sizeof(types) / sizeof(types[0]); i += 2)
        if (!strcasecmp(suffix, types[i]))
            return types[i + 1];
    return "application/octet-stream";
}

static void write_url_path(FILE *page, const char *path, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = (unsigned char)path[i];
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            (byte >= '0' && byte <= '9') || strchr("-._~/", byte))
            fputc(byte, page);
        else
            fprintf(page, "%%%02X", (unsigned)byte);
    }
}

static void write_html_name(FILE *page, const char *name) {
    for (; *name; ++name) {
        if (*name == '&')
            fputs("&amp;", page);
        else if (*name == '<')
            fputs("&lt;", page);
        else if (*name == '>')
            fputs("&gt;", page);
        else
            fputc((unsigned char)*name, page);
    }
}

// Формирует HTML из открытого каталога и закрывает его дескриптор
static FILE *directory_page(int fd, const char *path) {
    DIR *directory = fdopendir(fd);
    if (!directory) {
        int saved = errno;
        close(fd);
        errno = saved;
        return NULL;
    }
    FILE *page = tmpfile();
    if (!page) {
        int saved = errno;
        closedir(directory);
        errno = saved;
        return NULL;
    }

    fputs("<!doctype html>\n<html lang=\"ru\"><head><meta charset=\"utf-8\">"
          "<title>Файлы</title></head><body><h1>Файлы в /", page);
    write_html_name(page, path);
    fputs("</h1>\n", page);
    if (*path) {
        fputs("<p><a href=\"/", page);
        const char *slash = strrchr(path, '/');
        if (slash) {
            write_url_path(page, path, (size_t)(slash - path));
            fputc('/', page);
        }
        fputs("\">На уровень выше</a></p>\n", page);
    }
    fputs("<ul>\n", page);
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry)
            break;
        const char *name = entry->d_name;
        struct stat info;
        if (*name == '.' || fstatat(fd, name, &info, AT_SYMLINK_NOFOLLOW) < 0 ||
            (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode)))
            continue;
        const char *suffix = S_ISDIR(info.st_mode) ? "/" : "";
        fputs("<li><a href=\"/", page);
        if (*path) {
            write_url_path(page, path, strlen(path));
            fputc('/', page);
        }
        write_url_path(page, name, strlen(name));
        fprintf(page, "%s\">", suffix);
        write_html_name(page, name);
        fprintf(page, "%s</a></li>\n", suffix);
    }
    int saved = errno;
    closedir(directory);
    fputs("</ul></body></html>\n", page);
    if (!saved && ferror(page))
        saved = EIO;
    if (!saved && (fflush(page) == EOF || fseek(page, 0, SEEK_SET) != 0))
        saved = errno;
    if (saved) {
        fclose(page);
        errno = saved;
        return NULL;
    }
    return page;
}

// Отправляет заголовки и тело для GET. Для HEAD завершает ответ после заголовков
static void reply(int client, const char *status, const char *error, int head, const char *type, int file,
                  uintmax_t size) {
    FILE *output = fdopen(client, "w"); // Поток stdio для записи в клиентский сокет
    checked(output ? 0 : -1, "fdopen");
    if (error) {
        syslog(LOG_WARNING, "HTTP %s", error);
        type = "text/plain; charset=utf-8";
        size = strlen(error + 4) + 1; // Текст после кода статуса и символ '\n'
    }
    fprintf(output, "HTTP/1.1 %s\r\n", error ? error : status);
    if (type)
        fprintf(output, "Content-Type: %s\r\n", type);
    if (error || strcmp(status, "204 No Content"))
        fprintf(output, "Content-Length: %ju\r\n", size);
    if (error && !strncmp(error, "405", 3))
        fputs("Allow: GET, HEAD, PUT\r\n", output);
    fputs("Connection: close\r\n\r\n", output);
    if (!head && error)
        fprintf(output, "%s\n", error + 4);
    while (!head && !error && size && !ferror(output)) {
        char buffer[16384]; // Размер порции ограничен 16 КиБ
        size_t wanted = size < sizeof(buffer) ? (size_t)size : sizeof(buffer);
        ssize_t count = read(file, buffer, wanted);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            syslog(LOG_ERR, "static file read failed or ended early");
            break;
        }
        size -= fwrite(buffer, 1, (size_t)count, output); // Байты идут как есть
    }
    int write_error = ferror(output);
    if (fclose(output) == EOF || write_error) // Сбрасывает буфер и закрывает сокет
        syslog(LOG_WARNING, "could not send HTTP response");
}

// Читает запрос, разрешает путь и выбирает HTTP-ответ
static void serve_client(int client, int root) {
    const struct timeval timeout = {.tv_sec = 5}; // Лимит одной операции ввода-вывода
    checked(setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), "recv timeout");
    checked(setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)), "send timeout");
    char request[8193]; // 8 КиБ для заголовков и байт для '\0'
    struct http_request parsed = {.method = METHOD_UNKNOWN};
    const char *body, *type = NULL, *status = "200 OK";
    size_t body_size;
    int file = -1;
    FILE *page = NULL;
    struct stat info = {0};
    const char *error = read_request(client, request, sizeof(request) - 1, &body, &body_size);
    if (!error)
        error = parse_request(request, &parsed);
    int want_directory = 0;
    if (!error) {
        const char *last = strrchr(parsed.path, '/');
        last = last ? last + 1 : parsed.path;
        want_directory = !*last || !strcmp(last, ".") || !strcmp(last, "..");
        if (normalize_path(parsed.path) < 0)
            error = "403 Forbidden";
        else if (parsed.method == METHOD_PUT && (want_directory || !*parsed.path))
            error = "409 Conflict";
    }
    if (!error) {
        const char *path = parsed.path;
        int directory = *path ? open_parent(root, &parsed.path) : dup(root);
        if (parsed.method == METHOD_PUT) {
            error = directory < 0 ? put_error("open parent directory") :
                    put_file(client, directory, &parsed, body, body_size, &status);
        } else {
            if (directory >= 0) {
                const char *name = *path ? parsed.path : ".";
                int flags = O_RDONLY | O_NONBLOCK | O_NOFOLLOW;
                file = openat(directory, name, flags | (want_directory ? O_DIRECTORY : 0));
            }
            if (file < 0)
                error = errno == EACCES || errno == EPERM || errno == ELOOP ?
                        "403 Forbidden" : "404 Not Found";
            else if (fstat(file, &info) < 0)
                error = "404 Not Found";
            else if (S_ISDIR(info.st_mode)) {
                if (faccessat(file, ".", X_OK, AT_EACCESS) < 0) {
                    error = "403 Forbidden";
                } else {
                    page = directory_page(file, path);
                    file = page ? fileno(page) : -1;
                    if (file < 0 || fstat(file, &info) < 0) {
                        syslog(LOG_ERR, "directory page: %s", strerror(errno));
                        error = "500 Internal Server Error";
                    } else {
                        type = "text/html; charset=utf-8";
                    }
                }
            } else if (!S_ISREG(info.st_mode))
                error = "404 Not Found";
            else
                type = content_type(parsed.path);
        }
        if (directory >= 0)
            close(directory);
    }
    if (!error || *error) // При EOF без запроса отправлять ответ незачем
        reply(client, status, error, parsed.method == METHOD_HEAD, type, file, (uintmax_t)info.st_size);
    if (page)
        fclose(page);
    else if (file >= 0)
        close(file);
}

// Открывает каталог сайта, привязывает TCP-сокет и запускает цикл accept()
int main(int argc, char **argv) {
    const char *address = "127.0.0.1", *port_arg = "8080";
    int foreground = 0, option;
    while ((option = getopt(argc, argv, "fa:p:")) != -1) {
        if (option == 'f')
            foreground = 1;
        else if (option == 'a')
            address = optarg;
        else if (option == 'p')
            port_arg = optarg;
        else
            return EXIT_FAILURE;
    }
    char *end;
    long port = strtol(port_arg, &end, 10);
    struct sockaddr_in endpoint = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (argc - optind > 1 || *end || port < 1 || port > 65535 ||
        inet_pton(AF_INET, address, &endpoint.sin_addr) != 1) {
        fprintf(stderr, "Usage: %s [-f] [-a IPv4] [-p PORT] [DOCUMENT_ROOT]\n", argv[0]);
        return EXIT_FAILURE;
    }
    openlog("webd", LOG_PID | LOG_PERROR, LOG_DAEMON);
    // открываем каталог сайта
    int root = checked(open(optind < argc ? argv[optind] : "www", O_RDONLY | O_DIRECTORY), "root");
    // создаем потоковый ip сокет
    int listener = checked(socket(AF_INET, SOCK_STREAM, 0), "socket");
    int reuse = 1;
    checked(setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)), "setsockopt");
    // закрепляем за сокетом адрес и порт
    checked(bind(listener, (struct sockaddr *)&endpoint, sizeof(endpoint)), "bind");
    // переводим сокет в режим прослушивания (64 размер очереди ожидающих соединений)
    checked(listen(listener, 64), "listen");
    if (!foreground)
        detach();
    // освобождение записи о зомби
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR || signal(SIGCHLD, SIG_IGN) == SIG_ERR)
        checked(-1, "signal");
    syslog(LOG_INFO, "listening on %s:%ld", address, port);
    for (;;) {
        // извлекаем очередное соединение
        int client = accept(listener, NULL, NULL); // Отдельный сокет клиента
        if (client >= 0) {
            pid_t worker = fork(); // 0 у потомка, PID у родителя, -1 при сбое
            if (worker == 0) {
                close(listener); // У потомка остаётся сокет конкретного клиента
                serve_client(client, root);
                _exit(EXIT_SUCCESS); // Ядро закроет оставшиеся дескрипторы
            }
            if (worker < 0)
                syslog(LOG_ERR, "fork client: %s", strerror(errno));
            close(client); // Родитель сразу возвращается к приёму соединений
        } else if (errno != EINTR && errno != ECONNABORTED) {
            syslog(LOG_ERR, "accept: %s", strerror(errno));
            sleep(1);
        }
    }
}
