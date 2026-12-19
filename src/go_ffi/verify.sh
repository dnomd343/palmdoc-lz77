#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project=$(CDPATH= cd -- "$root/../.." && pwd)
build="$project/build/go-ffi"
work=$(mktemp -d "${TMPDIR:-/tmp}/palmdoc-go-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
export GOCACHE="${GOCACHE:-$build/go-cache}"
export CGO_ENABLED=0 GOWORK=off
host_arch=$(go env GOHOSTARCH)
host="$(go env GOHOSTOS)/$host_arch"
if [ "${1:-}" = --matrix ]; then
    # Mobile app targets need an external linker, outside this CGO-free matrix.
    set -- $(go tool dist list | awk -F/ '$1 !~ /^(android|ios)$/ && $2 ~ /^(386|amd64|arm|arm64|loong64|ppc64le|riscv64|s390x)$/')
elif [ "$#" = 0 ]; then
    set -- "$host"
fi

mkdir -p "$GOCACHE" "$work"/module "$work"/inputs
cp "$root/verify/verify.go" "$work/module/main.go"
corpus=${PALMDOC_CORPUS:-$project/benchmarks/datasets/blocks}
for block in "$corpus"/*.raw; do
    if [ -f "$block" ]; then cp "$block" "$work/inputs/"; fi
done
python3 -B "$root/verify/smoke.py" "$work/inputs"
"${CXX:-c++}" -std=c++20 -O3 -I"$project/include" "$root/verify/fixtures.cc" -o "$work/fixtures-gen"
"$work/fixtures-gen" "$work/fixtures" "$work"/inputs/*.raw
module=$(awk '$1 == "module" { print $2 }' "$root/release/go.mod")
(cd "$work/module" &&
    go mod init example.com/palmdoc-verify &&
    go mod edit "-require=$module@v0.0.0" "-replace=$module=$root/release")

run_linux() {
    target=$1
    shift
    executable=$1
    shift
    case ${target#*/} in
        386) set -- -cpu pentium3 "$executable" "$executable" "$@"; emulator=i386 ;;
        arm) set -- -cpu cortex-a7 "$executable" "$executable" "$@"; emulator=arm ;;
        loong64) set -- "$executable" "$executable" "$@"; emulator=loongarch64 ;;
        *)
            docker run --rm --platform "$target" -v "$work:/work:ro" \
                --entrypoint "$executable" "${LINUX_IMAGE:-alpine:3.24}" "$@"
            return
            ;;
    esac
    # Run QEMU explicitly for these guests and pass the guest's argv[0].
    docker run --rm --env QEMU_PRESERVE_ARGV0=1 --platform "linux/$host_arch" \
        -v "$work:/work:ro" --entrypoint "/usr/bin/qemu-$emulator" \
        "${QEMU_IMAGE:-tonistiigi/binfmt:latest}" "$@"
}

for target do
    os=${target%/*}
    arch=${target#*/}
    case $arch in
        arm) export GOARM=7 ;;
        386) export GO386=softfloat ;;
    esac
    printf '%s\n' "Verifying $target"
    (cd "$work/module" && GOOS="$os" GOARCH="$arch" go build -o "$work/verify" .)
    (cd "$root/release" && GOOS="$os" GOARCH="$arch" go test -c -o "$work/codec.test" .)
    if [ "$target" = "$host" ]; then
        "$work/codec.test"
        "$work/verify" "$work/fixtures" "$work"/inputs/*.raw
    elif [ "$os" = linux ]; then
        run_linux "$target" /work/codec.test
        (
            set -- /work/fixtures
            for path in "$work"/inputs/*.raw; do set -- "$@" "/work/inputs/${path##*/}"; done
            run_linux "$target" /work/verify "$@"
        )
    else
        printf 'built %s; execution requires that operating system\n' "$target"
    fi
done
