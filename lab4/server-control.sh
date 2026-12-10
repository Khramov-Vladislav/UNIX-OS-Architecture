#!/bin/sh
set -eu

valid_pid() {
    case "$1" in
        ''|0*|*[!0-9]*) return 1 ;;
    esac
}

process_stamp() {
    LC_ALL=C ps -p "$1" -o ucomm= -o lstart=
}

state_file=.webd/pid
lock_dir=.webd/control
mkdir -p .webd
if ! mkdir "$lock_dir"; then
    printf 'Не удалось получить блокировку управления webd (%s).\n' "$lock_dir" >&2
    exit 1
fi

pending_pid=
cleanup() {
    if [ -n "$pending_pid" ]; then
        kill -TERM "$pending_pid" 2>/dev/null || true
    fi
    rm -f "$lock_dir/pid"
    rmdir "$lock_dir"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

saved_pid=
saved_stamp=
if [ -f "$state_file" ]; then
    {
        IFS= read -r saved_pid && IFS= read -r saved_stamp
    } < "$state_file"
fi

managed_running=false
if valid_pid "$saved_pid" && kill -0 "$saved_pid" 2>/dev/null; then
    stamp=$(process_stamp "$saved_pid")
    if [ "$stamp" = "$saved_stamp" ]; then
        managed_running=true
    fi
fi

case "$1" in
    start)
        if [ "$managed_running" = true ]; then
            printf 'Демон webd уже запущен (PID %s).\n' "$saved_pid"
            exit 0
        fi
        pid=$(./webd)
        if ! valid_pid "$pid"; then
            printf 'Сервер не вернул PID демона.\n' >&2
            exit 1
        fi
        pending_pid=$pid
        stamp=$(process_stamp "$pid")
        printf '%s\n%s\n' "$pid" "$stamp" > "$lock_dir/pid"
        mv -f "$lock_dir/pid" "$state_file"
        pending_pid=
        printf 'Демон webd запущен на 127.0.0.1:8080 (PID %s).\n' "$pid"
        ;;
    stop)
        pid=${WEBD_STOP_PID:-$saved_pid}
        if [ -z "$pid" ] || { [ "$pid" = "$saved_pid" ] && [ "$managed_running" = false ]; }; then
            rm -f "$state_file"
            printf 'Демон, запущенный через make start, уже остановлен.\n'
            exit 0
        fi
        if ! valid_pid "$pid"; then
            printf 'Некорректный PID демона (%s).\n' "$pid" >&2
            exit 1
        fi
        if [ "$pid" != "$saved_pid" ]; then
            process_name=$(ps -p "$pid" -o comm=) || {
                printf 'Не удалось получить сведения о процессе %s.\n' "$pid" >&2
                exit 1
            }
            case "$process_name" in
                webd|*/webd) ;;
                *)
                    printf 'У процесса %s другое имя (%s).\n' "$pid" "$process_name" >&2
                    exit 1 ;;
            esac
        fi
        kill -TERM "$pid"
        if [ "$pid" = "$saved_pid" ]; then
            attempts=0
            while process_state=$(ps -p "$pid" -o stat=); do
                case "$process_state" in
                    *Z*) break ;;
                esac
                if [ "$attempts" -eq 20 ]; then
                    printf 'Демон webd (PID %s) ещё завершает работу.\n' "$pid" >&2
                    exit 1
                fi
                sleep 0.1
                attempts=$((attempts + 1))
            done
            rm -f "$state_file"
            printf 'Демон webd остановлен (PID %s).\n' "$pid"
        else
            printf 'Демону webd (PID %s) отправлен SIGTERM.\n' "$pid"
        fi
        ;;
    *) exit 2 ;;
esac
