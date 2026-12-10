vlad@MacBook-Air-vlad lab4 % url=http://127.0.0.1:8080
vlad@MacBook-Air-vlad lab4 % curl -i "$url/file.txt"
HTTP/1.1 200 OK
Content-Type: text/plain; charset=utf-8
Content-Length: 7
Connection: close

Helllo
vlad@MacBook-Air-vlad lab4 % tmp=$(mktemp -d)
vlad@MacBook-Air-vlad lab4 % curl -fsS -o "$tmp/image.png" "$url/image.png"
vlad@MacBook-Air-vlad lab4 %
vlad@MacBook-Air-vlad lab4 % curl -I "$url/image.png"
HTTP/1.1 200 OK
Content-Type: image/png
Content-Length: 164
Connection: close

vlad@MacBook-Air-vlad lab4 % curl -i "$url/missing"
HTTP/1.1 404 Not Found
Content-Type: text/plain; charset=utf-8
Content-Length: 10
Connection: close

Not Found
vlad@MacBook-Air-vlad lab4 % curl -i -X POST "$url/file.txt"
HTTP/1.1 405 Method Not Allowed
Content-Type: text/plain; charset=utf-8
Content-Length: 19
Connection: close
Allow: GET, HEAD

Method Not Allowed
vlad@MacBook-Air-vlad lab4 % curl -i --http1.1 -H 'Host:' "$url/file.txt"
HTTP/1.1 400 Bad Request
Content-Type: text/plain; charset=utf-8
Content-Length: 12
Connection: close

Bad Request
vlad@MacBook-Air-vlad lab4 % open "$tmp"
vlad@MacBook-Air-vlad lab4 % curl -fsS -o "$tmp/image.png" "$url/image.png"
vlad@MacBook-Air-vlad lab4 % open "$tmp"
vlad@MacBook-Air-vlad lab4 % ls
Makefile           task.md            webd*
README.md          theory.md          webd.c
server-control.sh  unix-07.pdf        www/
vlad@MacBook-Air-vlad lab4 % ls www
file.txt   image.png  new/
vlad@MacBook-Air-vlad lab4 % ls www/new/
new.txt
vlad@MacBook-Air-vlad lab4 % curl "$url/file.txt"
Helllo
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/file.txt"
Helllo
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/new/../file.txt"
Forbidden
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/new/../../../../etc/passwd"
Forbidden
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/new/../file.txt"
vlad@MacBook-Air-vlad lab4 % man realpath
vlad@MacBook-Air-vlad lab4 % man 3 realpath
vlad@MacBook-Air-vlad lab4 % chmod 000 www/new
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/new/new.txt"
newfile
vlad@MacBook-Air-vlad lab4 % stat www/new/
16777230 21564428 drwx------ 3 vlad staff 0 96 "Dec  3 14:52:58 2026" "Dec  3 14:52:47 2026" "Dec  3 14:52:48 2026" "Dec  3 14:04:59 2026" 4096 0 0 www/new/
vlad@MacBook-Air-vlad lab4 % chmod -x www/new
vlad@MacBook-Air-vlad lab4 % stat www/new/
16777230 21564428 drw------- 3 vlad staff 0 96 "Dec  3 14:52:58 2026" "Dec  3 14:52:47 2026" "Dec  3 14:53:16 2026" "Dec  3 14:04:59 2026" 4096 0 0 www/new/
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/new/new.txt"
Forbidden
vlad@MacBook-Air-vlad lab4 % curl -i --path-as-is "$url/new/new.txt"
HTTP/1.1 403 Forbidden
Content-Type: text/plain; charset=utf-8
Content-Length: 10
Connection: close

Forbidden
vlad@MacBook-Air-vlad lab4 % chmod 000 www/file.txt
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/file.txt"
Helllo
vlad@MacBook-Air-vlad lab4 % stat www/file.txt
16777230 19391256 -r-------- 1 vlad staff 0 7 "Dec  3 14:53:45 2026" "Nov 26 11:46:20 2026" "Dec  3 14:53:44 2026" "Nov 21 13:40:53 2026" 4096 8 0x40 www/file.txt
vlad@MacBook-Air-vlad lab4 % chmod -r www/file.txt
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/file.txt"
Helllo
vlad@MacBook-Air-vlad lab4 % stat www/file.txt
16777230 19391256 -r-------- 1 vlad staff 0 7 "Dec  3 14:53:45 2026" "Nov 26 11:46:20 2026" "Dec  3 14:54:10 2026" "Nov 21 13:40:53 2026" 4096 8 0x40 www/file.txt
vlad@MacBook-Air-vlad lab4 % chmod u-r www/file.txt
vlad@MacBook-Air-vlad lab4 % stat www/file.txt
16777230 19391256 -r-------- 1 vlad staff 0 7 "Dec  3 14:53:45 2026" "Nov 26 11:46:20 2026" "Dec  3 14:54:26 2026" "Nov 21 13:40:53 2026" 4096 8 0x40 www/file.txt
vlad@MacBook-Air-vlad lab4 % chmod u-r www/file.txt
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/file.txt"
Helllo
vlad@MacBook-Air-vlad lab4 % curl --path-as-is "$url/file.txt" -I
HTTP/1.1 200 OK
Content-Type: text/plain; charset=utf-8
Content-Length: 7
Connection: close

vlad@MacBook-Air-vlad lab4 % curl -T unix-07.pdf http://127.0.0.1:8080/test.pdf
Method Not Allowed
vlad@MacBook-Air-vlad lab4 % curl -T unix-07.pdf http://127.0.0.1:8080/test.pdf -v
*   Trying 127.0.0.1:8080...
* Connected to 127.0.0.1 (127.0.0.1) port 8080
> PUT /test.pdf HTTP/1.1
> Host: 127.0.0.1:8080
> User-Agent: curl/8.7.1
> Accept: */*
> Content-Length: 200021
>
* upload completely sent off: 200021 bytes
< HTTP/1.1 405 Method Not Allowed
< Content-Type: text/plain; charset=utf-8
< Content-Length: 19
< Connection: close
< Allow: GET, HEAD
<
Method Not Allowed
* Closing connection
vlad@MacBook-Air-vlad lab4 %