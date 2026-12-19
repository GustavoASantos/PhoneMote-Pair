#!/bin/sh
# Builds boot.dol with the official devkitPPC image and packages it for the SD card:
#   dist/apps/PhoneMotePair/{boot.dol,meta.xml,icon.png}
set -e
cd "$(dirname "$0")"
docker run --rm -v "$PWD":/src -w /src devkitpro/devkitppc:latest sh -c 'make clean >/dev/null; make'
mkdir -p dist/apps/PhoneMotePair
cp boot.dol meta.xml icon.png dist/apps/PhoneMotePair/
echo "SD card files: $PWD/dist/apps/PhoneMotePair"
