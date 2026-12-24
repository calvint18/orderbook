#!/bin/sh
# Shows the pages in web/ with the saved tournaments. Needs Python 3.
set -e
cd "$(dirname "$0")"
folder=$(mktemp -d)
trap 'rm -r "$folder"' EXIT
trap 'exit 0' INT TERM
cp index.html tournament.html engine.js "$folder"
cp -r ../arena/results "$folder/results"
echo "http://localhost:${1:-8000}/tournament.html"
python3 -m http.server "${1:-8000}" --bind 127.0.0.1 --directory "$folder"
