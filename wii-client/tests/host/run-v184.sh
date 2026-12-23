#!/bin/sh
# Host tests (ASan/UBSan) for KickWii v1.8.4: live buffer rules + pipeline model (live_buf.c) and audio converter (aud_conv.c).
cd "$(dirname "$0")" || exit 1
SRC=../../source
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN -I$SRC test-live-buf.c $SRC/live_buf.c -o test-live-buf || exit 1
./test-live-buf || exit 1
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN -I$SRC test-aud-conv.c $SRC/aud_conv.c -o test-aud-conv -lswresample -lavutil -lm || exit 1
ASAN_OPTIONS=detect_leaks=1 ./test-aud-conv || exit 1
echo "RESULT: PASS"
