#!/bin/sh
# Host tests (ASan/UBSan) for KickWii v1.8.5: HOME menu layout, pointer zones, D-pad navigation, exit choice and HBC stub check.
cd "$(dirname "$0")" || exit 1
SRC=../../source
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN -I$SRC test-home-menu.c -o test-home-menu || exit 1
./test-home-menu
