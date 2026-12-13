#!/usr/bin/env bash
# Host tests: the C tile codec, then the phone's Java decoder against the C
# encoder's output. Needs a C compiler and a JDK (any version >= 8).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$here/.."
out="$here/out"
mkdir -p "$out/classes"

cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
   -I"$root/components/esp_lcd_bb9780/src" \
   -o "$out/test_codec" "$here/test_codec.c" "$root/components/esp_lcd_bb9780/src/bb9780_codec.c"
"$out/test_codec" "$out/vectors.bin"

javac -d "$out/classes" "$root/phone/src/com/brisk4t/bbdisplay/Rle.java" "$root/phone/src/com/brisk4t/bbdisplay/Pack.java" \
      "$here/RleTest.java"
java -cp "$out/classes" com.brisk4t.bbdisplay.RleTest "$out/vectors.bin"
