#!/bin/bash
#
# release.sh - build the release files for the tag at HEAD.
#
# Output, in ../rtl-wmbus-dist/<version>/ (or $RELEASE_OUT):
#
#   rtl_wmbus-<v>-linux-x86_64.tar.gz    Linux x86_64, static
#   rtl_wmbus-<v>-windows-x86_64.zip     Windows 64-bit (mingw)
#   rtl_wmbus-<v>-windows-x86.zip        Windows 32-bit (mingw)
#   rtl_wmbus-<v>-android-arm64.zip      Android 6.0+ arm64, static (NDK)
#   rtl-wmbus_<v>_<arch>.deb             Debian/Ubuntu packages with static binaries:
#                                        amd64, i386, arm64, armhf-rpi1, armhf-rpi2
#   SHA256SUMS
#
# Other files in the output folder (e.g. release notes) are left alone.
#
# Requirements on the host:
#   gcc, x86_64-w64-mingw32-gcc, i686-w64-mingw32-gcc, dpkg-deb, zip, unzip, curl,
#   and podman or docker for the i386 and ARM builds (they run in a Debian container).
#   The Android NDK is taken from $ANDROID_NDK, or downloaded once to ~/.cache/rtl-wmbus.
#
# Optional output test:
#   RELEASE_TEST_FILES="a.cu8 b.cu8" tools/release.sh
#   decodes the first 40 MB of each file with every Linux and Android binary (the foreign
#   ones under qemu) and compares the output with the native amd64 build. A file with
#   169.xxxM in its name is decoded in mode N at that frequency.

set -euo pipefail
umask 022

# ---------------------------------------------------------------------------------------
# Settings
# ---------------------------------------------------------------------------------------

REPO=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=docker.io/library/debian:12          # container for the i386 and ARM builds

NDK_VERSION=r27c
NDK_SHA1=090e8083a715fdb1a3e402d0763c388abb03fb4e
NDK_DIR=${ANDROID_NDK:-${XDG_CACHE_HOME:-$HOME/.cache}/rtl-wmbus/android-ndk-$NDK_VERSION}

# Cross builds in the container: name, toolchain triplet, compiler flags.
# armhf-rpi1 uses the armel toolchain: Debian's armhf libc needs ARMv7, armel's runs on ARMv6.
CROSS_TARGETS=(
    "i386        i686-linux-gnu       -march=i686"
    "armhf-rpi1  arm-linux-gnueabi    -march=armv6 -mtune=arm1176jzf-s -mfpu=vfp -mfloat-abi=softfp"
    "armhf-rpi2  arm-linux-gnueabihf  -march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard"
    "arm64       aarch64-linux-gnu    -march=armv8-a"
)

# Debian packages: binary name, Debian architecture, note for the description.
DEB_TARGETS=(
    "amd64       amd64"
    "i386        i386   (i686)"
    "armhf-rpi1  armhf  for ARMv6 (Raspberry Pi 1 and Zero)"
    "armhf-rpi2  armhf  for ARMv7 with NEON (Raspberry Pi 2 and later)"
    "arm64       arm64"
)

# Output test under qemu: binary name, qemu program, emulated CPU.
TEST_TARGETS=(
    "i386           qemu-i386     pentium3"
    "armhf-rpi1     qemu-arm      arm1176"
    "armhf-rpi2     qemu-arm      cortex-a7"
    "arm64          qemu-aarch64  cortex-a53"
    "android-arm64  qemu-aarch64  cortex-a53"
)

die() { echo "release.sh: $*" >&2; exit 1; }

# ---------------------------------------------------------------------------------------
# Checks: a clean tree on a tag that matches debian/changelog
# ---------------------------------------------------------------------------------------

check_repo() {
    cd "$REPO"
    VERSION=$(git describe --tags --exact-match 2>/dev/null) || die "HEAD is not on a tag"
    [ -z "$(git status --porcelain --untracked-files=no)" ] || die "uncommitted changes"
    COMMIT=$(git rev-parse HEAD)

    DEB_VERSION=$(sed -n '1s/^[^(]*(\([^)]*\)).*/\1/p' debian/changelog)
    [ "${DEB_VERSION%-*}" = "$VERSION" ] || die "debian/changelog is at $DEB_VERSION, the tag is $VERSION"
    DEB_MAINTAINER=$(sed -n 's/^ -- \(.*>\).*/\1/p' debian/changelog | head -1)

    ENGINE=$(command -v podman || command -v docker) || die "podman or docker needed"
    OUT=${RELEASE_OUT:-$REPO/../rtl-wmbus-dist/$VERSION}
}

# ---------------------------------------------------------------------------------------
# Work folder: a clean copy of the tagged source
# ---------------------------------------------------------------------------------------

prepare_work() {
    WORK=$(mktemp -d)
    trap 'rm -rf "$WORK"' EXIT
    mkdir -p "$WORK/src" "$WORK/bin" "$WORK/test" "$OUT"
    rm -f "$OUT"/*.deb "$OUT"/*.tar.gz "$OUT"/*.zip "$OUT"/SHA256SUMS
    git archive HEAD | tar -x -C "$WORK/src"

    # Licence text for the archives: the header of rtl_wmbus.c.
    sed -n '1,/^ \*\//p' rtl_wmbus.c \
        | sed -e 's#^/\*-##' -e 's#^ \*/##' -e 's#^ \* \?##' \
        | sed '/./,$!d' > "$WORK/LICENSE.txt"
}

# The version comes from the tag, not from git: BRANCH= keeps the branch name out of it,
# CHANGES= skips "git status" (there is no git in the work folder).
make_vars() { echo "TAG=$VERSION COMMIT_HASH=$COMMIT BRANCH= CHANGES="; }

# Build in the work folder: name, compiler, strip program ("" to skip), extra CFLAGS.
build_on_host() {
    local name=$1 cc=$2 strip=$3 cflags=${4:-}
    (
        cd "$WORK/src"
        make $(make_vars) clean >/dev/null
        make $(make_vars) CC="$cc" CFLAGS="-static $cflags" >/dev/null 2>&1
    )
    local binary=$WORK/src/build/rtl_wmbus
    [ -f "$binary" ] || binary=$binary.exe
    [ -f "$binary" ] || die "$name: build failed"
    [ -z "$strip" ] || "$strip" "$binary"
    cp "$binary" "$WORK/bin/rtl_wmbus.$name"
}

# ---------------------------------------------------------------------------------------
# Host builds: Linux, Windows, Android
# ---------------------------------------------------------------------------------------

build_linux_and_windows() {
    build_on_host amd64 gcc strip

    # Windows: stripped by the linker. strip would write the current time into the PE
    # header; without it the same tag always gives the same .exe.
    build_on_host windows-x86_64 x86_64-w64-mingw32-gcc "" "-s -Wl,--no-insert-timestamp"
    build_on_host windows-x86    i686-w64-mingw32-gcc   "" "-s -Wl,--no-insert-timestamp"
}

fetch_ndk() {
    [ -x "$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" ] && return
    [ -z "${ANDROID_NDK:-}" ] || die "no NDK in $ANDROID_NDK"
    echo "Downloading Android NDK $NDK_VERSION"
    mkdir -p "$(dirname "$NDK_DIR")"
    curl -fsSL -o "$WORK/ndk.zip" "https://dl.google.com/android/repository/android-ndk-$NDK_VERSION-linux.zip"
    echo "$NDK_SHA1  $WORK/ndk.zip" | sha1sum -c --quiet || die "NDK checksum mismatch"
    unzip -q "$WORK/ndk.zip" -d "$(dirname "$NDK_DIR")"
    rm "$WORK/ndk.zip"
}

# Android arm64, API 23 (Android 6.0): the complex functions are declared from API 23 on.
# Static, so the binary does not need Android's runtime linker. Bionic refuses a static
# executable whose TLS segment is aligned to less than 64 bytes; below API 29 the NDK does
# not take care of that, so a 64-byte aligned ELF TLS variable is added (-fno-emulated-tls).
# There is no armv7 build: it could not be tested (qemu lacks a syscall 32-bit bionic needs).
build_android() {
    fetch_ndk
    local bin=$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin
    echo '__attribute__((used, aligned(64))) __thread char rtl_wmbus_tls_align;' > "$WORK/tls_align.c"
    build_on_host android-arm64 "$bin/aarch64-linux-android23-clang" "$bin/llvm-strip" \
        "-fno-emulated-tls $WORK/tls_align.c"
}

# ---------------------------------------------------------------------------------------
# Cross builds in a container: i386 and ARM
# ---------------------------------------------------------------------------------------

# Runs in the container, with the work folder at /w.
container_build_script() {
    cat <<'EOF'
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get -qq update >/dev/null
apt-get -qq install -y --no-install-recommends make \
    gcc-i686-linux-gnu      libc6-dev-i386-cross \
    gcc-arm-linux-gnueabi   libc6-dev-armel-cross \
    gcc-arm-linux-gnueabihf libc6-dev-armhf-cross \
    gcc-aarch64-linux-gnu   libc6-dev-arm64-cross >/dev/null 2>&1

while read -r name triplet flags; do
    rm -rf /tmp/build && cp -r /w/src /tmp/build && cd /tmp/build
    make $MAKE_VARS clean >/dev/null
    make $MAKE_VARS CC="$triplet-gcc" CFLAGS="-static $flags" >/dev/null 2>&1
    "$triplet-strip" build/rtl_wmbus
    cp build/rtl_wmbus "/w/bin/rtl_wmbus.$name"
done < /w/cross_targets

# Rootful docker: give the files back to the user (rootless podman maps root to the user).
[ -z "${HOST_UID:-}" ] || chown -R "$HOST_UID:$HOST_GID" /w/bin
EOF
}

run_in_container() { # script file, extra engine options...
    local script=$1; shift
    "$ENGINE" run --rm -v "$WORK:/w:Z" "$@" "$IMAGE" bash "/w/$script"
}

build_cross() {
    printf '%s\n' "${CROSS_TARGETS[@]}" > "$WORK/cross_targets"
    container_build_script > "$WORK/build.sh"

    local owner=()
    case $ENGINE in
        *docker) owner=(-e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)") ;;
    esac
    run_in_container build.sh -e MAKE_VARS="$(make_vars)" "${owner[@]}"

    local target name
    for target in "${CROSS_TARGETS[@]}"; do
        read -r name _ <<<"$target"
        [ -s "$WORK/bin/rtl_wmbus.$name" ] || die "$name: build failed"
    done
}

# ---------------------------------------------------------------------------------------
# Optional output test
# ---------------------------------------------------------------------------------------

# Runs in the container: every binary must print the right version and decode each test
# file exactly like the native amd64 build.
container_test_script() {
    cat <<'EOF'
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get -qq update >/dev/null
apt-get -qq install -y --no-install-recommends qemu-user >/dev/null 2>&1

# Decode a file and print the checksum of the output, timestamps removed.
decode() { # command..., file as last argument
    local file=${*: -1} args=() freq
    freq=$(basename "$file" | grep -oE '169\.[0-9]+M' | head -1 || true)
    [ -z "$freq" ] || args=(-N "$freq")
    "${@:1:$#-1}" "${args[@]}" < "$file" 2>/dev/null \
        | sed -E 's/;[0-9]{4}-[0-9-]+ [0-9:.]+;/;TS;/' | md5sum | cut -c1-32
}

failed=0
while read -r name qemu cpu; do
    run=("$qemu" -cpu "$cpu" "/w/bin/rtl_wmbus.$name")
    version=$("${run[@]}" -V | tr '\n' ' ')
    [ "$version" = "rtl_wmbus: $VERSION $COMMIT " ] || { echo "$name: wrong version: $version"; failed=1; }
    for file in /w/test/*; do
        if [ "$(decode /w/bin/rtl_wmbus.amd64 "$file")" = "$(decode "${run[@]}" "$file")" ]; then
            echo "$name $(basename "$file"): same"
        else
            echo "$name $(basename "$file"): DIFFERENT"; failed=1
        fi
    done
done < /w/test_targets
exit $failed
EOF
}

run_tests() {
    [ -n "${RELEASE_TEST_FILES:-}" ] || return 0
    local file
    for file in $RELEASE_TEST_FILES; do
        [ -f "$file" ] || die "test file $file not found"
        head -c 40000000 "$file" > "$WORK/test/$(basename "$file")"
    done
    printf '%s\n' "${TEST_TARGETS[@]}" > "$WORK/test_targets"
    container_test_script > "$WORK/test.sh"
    run_in_container test.sh -e VERSION="$VERSION" -e COMMIT="$COMMIT" || die "test failed"
}

# ---------------------------------------------------------------------------------------
# Archives: tar.gz for Linux, zip for Windows and Android
# ---------------------------------------------------------------------------------------

# Folder with README.md and LICENSE.txt: folder name, line ending (lf or crlf).
archive_folder() {
    mkdir -p "$WORK/$1"
    cp README.md "$WORK/$1/"
    if [ "$2" = crlf ]; then
        sed 's/$/\r/' "$WORK/LICENSE.txt" > "$WORK/$1/LICENSE.txt"
    else
        cp "$WORK/LICENSE.txt" "$WORK/$1/"
    fi
}

zip_folder() { (cd "$WORK" && zip -qr - "$1") > "$OUT/$1.zip"; }

make_archives() {
    local dir arch

    dir=rtl_wmbus-$VERSION-linux-x86_64
    archive_folder "$dir" lf
    install -m 0755 "$WORK/bin/rtl_wmbus.amd64" "$WORK/$dir/rtl_wmbus"
    tar -C "$WORK" --owner=0 --group=0 -czf "$OUT/$dir.tar.gz" "$dir"

    for arch in x86_64 x86; do
        dir=rtl_wmbus-$VERSION-windows-$arch
        archive_folder "$dir" crlf
        cp "$WORK/bin/rtl_wmbus.windows-$arch" "$WORK/$dir/rtl_wmbus.exe"
        zip_folder "$dir"
    done

    dir=rtl_wmbus-$VERSION-android-arm64
    archive_folder "$dir" lf
    install -m 0755 "$WORK/bin/rtl_wmbus.android-arm64" "$WORK/$dir/rtl_wmbus"
    zip_folder "$dir"
}

# ---------------------------------------------------------------------------------------
# Debian packages, from debian/changelog, debian/copyright and debian/control
# ---------------------------------------------------------------------------------------

make_deb() { # binary name, Debian architecture, note for the description
    local name=$1 arch=$2 note=$3
    local root=$WORK/deb/$name doc=$WORK/deb/$name/usr/share/doc/rtl-wmbus

    mkdir -p "$root/DEBIAN" "$root/usr/bin" "$doc"
    install -m 0755 "$WORK/bin/rtl_wmbus.$name" "$root/usr/bin/rtl_wmbus"
    install -m 0644 debian/copyright "$doc/copyright"
    gzip -9n -c debian/changelog > "$doc/changelog.Debian.gz"
    gzip -9n -c README.md > "$doc/README.md.gz"
    chmod 0644 "$doc"/*

    cat > "$root/DEBIAN/control" <<EOF
Package: rtl-wmbus
Version: $DEB_VERSION
Architecture: $arch
Maintainer: $DEB_MAINTAINER
Installed-Size: $(du -sk "$root/usr" | cut -f1)
Depends: rtl-sdr
Section: hamradio
Priority: optional
Homepage: https://github.com/xaelsouth/rtl-wmbus
$(awk '/^Description:/{p=1} p' debian/control)
 .
 The binary is statically linked${note:+ $note}.
EOF
    dpkg-deb --root-owner-group -Zxz --build "$root" "$OUT/rtl-wmbus_${VERSION}_$name.deb" >/dev/null
}

make_debs() {
    local target name arch note
    for target in "${DEB_TARGETS[@]}"; do
        read -r name arch note <<<"$target"
        make_deb "$name" "$arch" "$note"
    done
}

# ---------------------------------------------------------------------------------------

main() {
    check_repo
    echo "Building $VERSION ($COMMIT) into $OUT"
    prepare_work
    build_linux_and_windows
    build_android
    build_cross
    run_tests
    make_archives
    make_debs
    (cd "$OUT" && sha256sum *.deb *.tar.gz *.zip > SHA256SUMS)
    echo "Done:"
    ls -l "$OUT"
}

main "$@"
