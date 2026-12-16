#!/usr/bin/env bash
set -euo pipefail
mkdir -p target
archive=target/sqlite-amalgamation-3540100.zip
if [[ ! -f $archive ]]; then
    curl --fail --location --retry 3 https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip -o "$archive"
fi
echo "0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9  $archive" | sha256sum -c -
python3 -m zipfile -e "$archive" target
