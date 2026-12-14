#!/bin/sh
# Builds TRDUMP.COM with Nestor80 (N80): https://github.com/Konamiman/Nestor80/releases
#   N80=/path/to/N80 sh tools/trdump/build.sh
set -e
cd "$(dirname "$0")"
: "${N80:=N80}"
"$N80" trdump.mac trdump.com --build-type abs --no-show-banner
ls -l trdump.com
