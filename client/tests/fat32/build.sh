#!/usr/bin/env bash
# Ubuntu 22.04 offline build. Usage: bash build.sh /absolute/deps /absolute/new-build
set -euo pipefail
umask 077
export LC_ALL=C
die() { printf '%s\n' "$*" >&2; exit 1; }
[[ $# == 2 && $1 == /* && $2 == /* ]] || die '请提供依赖目录、新构建目录两个绝对路径'
[[ -d $1 && ! -e $2 && ! -L $2 ]] || die '依赖目录缺失或构建目录已存在'
for tool in gcc g++ realpath; do command -v "$tool" >/dev/null || die "缺少 $tool"; done

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
client=$(cd -- "$here/../.." && pwd -P)
deps=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
[[ $out/ != "$client/"* && $out/ != "$deps/"* ]] || die '构建目录不能放在依赖或客户端源码目录内'
mbed="$deps/mbedtls-2.28.10"
zlib="$deps/zlib-1.3.1"
mini="$zlib/contrib/minizip"

c_sources=("$mbed"/library/*.c "$zlib"/*.c "$mini"/{ioapi,zip,unzip}.c)
cpp_sources=("$client"/source/{common,api,archive,engine,content_plan,transfer}.cpp "$here/driver.cpp")
for file in "$here/stubs/switch.h" "$deps/nlohmann/json.hpp" "$mbed/include/mbedtls/ssl.h" \
            "$zlib/zlib.h" "$mini/unzip.h" "${c_sources[@]}" "${cpp_sources[@]}"; do
    [[ -f $file ]] || die "缺少编译输入 $file"
done

# Refuse reuse even if the target was created between validation and mkdir.
mkdir -- "$out"
mkdir -- "$out/obj" "$out/tmp"
export TMPDIR="$out/tmp"
flags=(-O2 -pthread -D_FILE_OFFSET_BITS=64 -ffunction-sections -fdata-sections)
includes=(-I"$mbed/include" -I"$zlib" -I"$zlib/contrib")

# At most two C compilers; keep the larger C++ translation units sequential.
compile_c() {
    local i
    for ((i=$1; i<${#c_sources[@]}; i+=2)); do
        gcc -std=gnu11 "${flags[@]}" "${includes[@]}" -I"$mbed/library" \
            -DHAVE_UNISTD_H=1 -D_LARGEFILE64_SOURCE=1 \
            -c "${c_sources[i]}" -o "$out/obj/c-$i.o" || return 1
    done
}
printf 'C: %d files (2 workers)\n' "${#c_sources[@]}"
compile_c 0 & first=$!
compile_c 1 & second=$!
rc=0
wait "$first" || rc=1
wait "$second" || rc=1
(( rc == 0 )) || die '编译依赖失败'

for src in "${cpp_sources[@]}"; do
    name=${src##*/}
    printf 'C++: %s\n' "$name"
    g++ -std=gnu++17 "${flags[@]}" -I"$here/stubs" -I"$client/include" -I"$deps" \
        "${includes[@]}" -Wall -Wextra -Werror=return-type \
        -c "$src" -o "$out/obj/$name.o"
done
g++ -O2 -pthread -Wl,--gc-sections "$out"/obj/*.o -lm -o "$out/driver"
[[ -x $out/driver ]] || die '未能生成可执行程序'
printf 'Built %s/driver\n' "$out"
