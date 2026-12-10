CC ?= cc
CFLAGS ?= -O2
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic
DEMO_PORT ?= 18080

all: webd

webd: webd.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

demo: export WEBD_DEMO_PORT = $(DEMO_PORT)
demo: webd
	@/bin/bash -e -o pipefail -c '\
		port="$$WEBD_DEMO_PORT"; \
		pid=$$(./webd -a 127.0.0.1 -p "$$port" www); \
		[[ $$pid =~ ^[1-9][0-9]*$$ ]]; \
		cleanup() { kill -TERM "$$pid" 2>/dev/null || true; }; \
		trap cleanup EXIT; \
		trap "exit 130" INT; \
		trap "exit 143" TERM; \
		cr=$$(printf "\r"); \
		read_status() { \
			local status; \
			IFS= read -r -t 2 status || return 1; \
			status=$${status%"$$cr"}; \
			printf "%s %s\n" "$$1" "$$status"; \
			[[ $$status == "HTTP/1.1 200 OK" ]]; \
		}; \
		printf "Демон webd, PID %s, адрес 127.0.0.1:%s\n" "$$pid" "$$port"; \
		exec 3<>/dev/tcp/127.0.0.1/"$$port"; \
		exec 4<>/dev/tcp/127.0.0.1/"$$port"; \
		printf "GET /file.txt HTTP/1.1\r\nHost: localhost\r\n" >&3; \
		printf "HEAD /image.png HTTP/1.1\r\nHost: localhost\r\n" >&4; \
		sleep 0.3; \
		echo "Оба клиента ждут завершения заголовков. Потомки демона:"; \
		ps -ax -o pid,ppid,stat,comm | awk -v parent="$$pid" \
			"NR == 1 { print; next } \$$2 == parent { print; workers++ } END { exit workers < 2 }"; \
		printf "\r\n" >&4; \
		read_status "Второй клиент уже получил:" <&4; \
		printf "\r\n" >&3; \
		read_status "Первый клиент после завершения заголовков получил:" <&3; \
	'

start: webd
	@sh ./server-control.sh start

stop: export WEBD_STOP_PID = $(PID)
stop:
	@sh ./server-control.sh stop

clean:
	$(RM) webd

.PHONY: all demo start stop clean
