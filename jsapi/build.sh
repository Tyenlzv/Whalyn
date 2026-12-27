#!/bin/sh
# 交叉编译自编 bridge so。用法：sh build.sh
set -e
cd "$(dirname "$0")"
CC=${CC:-arm-linux-gnueabihf-gcc}
mkdir -p dist
$CC -shared -fPIC -O2 -nostdlib -D_FORTIFY_SOURCE=0 -Wall -Wextra \
    -Wl,-soname,libjsapi_bridge.so \
    -Iinclude -o dist/libjsapi_bridge.so src/bridge.c
ls -la dist/libjsapi_bridge.so
