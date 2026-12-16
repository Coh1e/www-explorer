#!/usr/bin/env bash
set -euo pipefail
mkdir -p target/vault-deps
cd target/vault-deps
source_package() {
    local name=$1 hash=$2 url=$3
    if [[ ! -f "$name.tar" ]]; then
        curl -fLsS --retry 3 "$url" -o "$name.tar.part"
        mv "$name.tar.part" "$name.tar"
    fi
    echo "$hash  $name.tar" | sha256sum -c -
    if [[ ! -f "$name/.$hash" ]]; then
        mkdir -p "$name"
        tar xf "$name.tar" --strip-components=1 -C "$name"
        touch "$name/.$hash"
    fi
}
source_package xml 98087fd181d9070724f3fbc65c7377db03038eb92bd882374daff44940138821 https://download.gnome.org/sources/libxml2/2.15/libxml2-2.15.4.tar.xz
source_package bear 6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14 https://bearssl.org/bearssl-0.6.tar.gz
source_package argon d177732879114c07a5ab7e6533e61d2c9dff204044335537c89ed16e7d3e4e2f https://codeload.github.com/P-H-C/phc-winner-argon2/tar.gz/62358ba2123abd17fccf2a108a301d4b52c01a7c
source_package sodium 9e4285c7a419e82dedb0be63a72eea357d6943bc3e28e6735bf600dd4883feaf https://download.libsodium.org/libsodium/releases/libsodium-1.0.21.tar.gz
