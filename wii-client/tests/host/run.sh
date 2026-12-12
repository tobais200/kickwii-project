#!/bin/sh
# Host unit tests for KickWii's emote handling (emote_text.c + chat_emote.c). No Wii, no network.
# usage: tests/host/run.sh
cd "$(dirname "$0")" || exit 1
SRC=../../source
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -I$SRC test-emotes.c $SRC/emote_text.c $SRC/chat_emote.c -o test-emotes || exit 1
./test-emotes
