#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project=$(CDPATH= cd -- "$root/../.." && pwd)
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --check ]; }; then
    printf 'usage: %s [--check]\n' "$0" >&2
    exit 2
fi

architectures="386 amd64 arm arm64 loong64 ppc64le riscv64 s390x"

work=$(mktemp -d "${TMPDIR:-/tmp}/palmdoc-go.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
zig=${ZIG:-zig}
objdump=${LLVM_OBJDUMP:-llvm-objdump}
clang=${CLANGXX:-clang++}
export ZIG_LOCAL_CACHE_DIR="$work/zig-cache"
export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$project/build/go-ffi/zig-cache}"

export GOWORK=off
export GOCACHE="${GOCACHE:-$project/build/go-ffi/go-cache}"
go_root=$(go env GOROOT)
min_go_root=$(GOTOOLCHAIN=go1.22.12 go env GOROOT)
mkdir -p "$work/release" "$ZIG_GLOBAL_CACHE_DIR" "$GOCACHE" "$work/disasm"
cp -R "$go_root/src/cmd/vendor/golang.org/x/arch" "$work/disasm/vendor-arch"
printf 'module golang.org/x/arch\n\ngo 1.22\n' > "$work/disasm/vendor-arch/go.mod"
cp "$root/gen/disasm.go" "$work/disasm/main.go"
cat > "$work/disasm/go.mod" <<'EOF'
module example.com/palmdoc-disasm

go 1.22

require golang.org/x/arch v0.0.0

replace golang.org/x/arch => ./vendor-arch
EOF
(cd "$work/disasm" && CGO_ENABLED=0 GOOS="$(go env GOHOSTOS)" GOARCH="$(go env GOHOSTARCH)" go build -o "$work/go-disasm" .)
object="$work/pdlz77_kernel.o"
for arch in $architectures; do
    printf '%s\n' "Generating $arch"
    cp "$project/include/palmdoc/palmdoc_lz77.h" "$work/"
    (cd "$work" && patch -s -F 0 palmdoc_lz77.h < "$root/gen/pdlz77_kernel.patch")
    python3 -B "$root/gen/compile.py" --zig "$zig" --clang "$clang" \
        "$arch" "$root/gen/pdlz77_kernel.cc" "$work" "$object"
    python3 -B "$root/gen/translate.py" --arch "$arch" --zig "$zig" --objdump "$objdump" \
        --disassembler "$work/go-disasm" --go-root "$go_root" --min-go-root "$min_go_root" "$object" "$work/release"
done

status=0
for arch in $architectures; do
    file="pdlz77_$arch.s"
    generated="$work/release/$file"
    if [ "${1:-}" = --check ]; then
        diff -u "$root/release/$file" "$generated" || status=1
    else
        cp "$generated" "$root/release/$file"
    fi
done
exit "$status"
