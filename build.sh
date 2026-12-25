#!/usr/bin/env bash
set -euo pipefail
export DEVKITPRO=/opt/devkitpro
export DEVKITA64=/opt/devkitpro/devkitA64
export PATH="$DEVKITA64/bin:$DEVKITPRO/tools/bin:$PATH"
cd "$(dirname "$0")"
make "$@"
