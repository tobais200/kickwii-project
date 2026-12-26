#!/bin/sh
# Host tests (ASan/UBSan) for KickWii v1.8.6: the save data screen only in the WAD channel (home_save_screen_wad).
cd "$(dirname "$0")" || exit 1
SRC=../../source
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN -I$SRC test-save-wad.c -o test-save-wad || exit 1
ASAN_OPTIONS=detect_leaks=1 ./test-save-wad
