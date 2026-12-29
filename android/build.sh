#!/bin/sh
# Builds the player that runs on the tablet: Java source to one small dex jar.
# Needs a JDK. Fetches Google's build tools (about 125 MB) on first use.
set -eu
cd "$(dirname "$0")"

out=${1:-build/orpheus-player.jar}
sdk=${ANDROID_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/orpheus/android/sdk}
repo=https://dl.google.com/android/repository

fetch() { # url sha1 directory
    archive=$(mktemp)
    echo "Downloading $1"
    curl -fsSL -o "$archive" "$repo/$1"
    echo "$2  $archive" | sha1sum -c - >/dev/null
    mkdir -p "$3"
    unzip -q -o "$archive" -d "$3"
    rm "$archive"
}

platform=$sdk/platforms/android-36/android.jar
d8=$sdk/build-tools/android-16/d8
[ -f "$platform" ] || fetch platform-36_r02.zip 2c1a80dd4d9f7d0e6dd336ec603d9b5c55a6f576 "$sdk/platforms"
[ -x "$d8" ] || fetch build-tools_r36_linux.zip b0b6376977657e8ad9b969bacf4093601da2c6fb "$sdk/build-tools"

mkdir -p "$(dirname "$out")"
classes=$(mktemp -d)
trap 'rm -r "$classes"' EXIT
javac -J-XX:TieredStopAtLevel=1 -nowarn -Xlint:-options --release 11 -cp "$platform" -d "$classes" src/dev/orpheus/*.java
"$d8" -JXX:TieredStopAtLevel=1 --release --min-api 23 --lib "$platform" --output "$out" "$classes"/dev/orpheus/*.class
echo "Built $out"
