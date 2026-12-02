#!/usr/bin/env bash
# SDL Sopwith for PSP: build and release script.
#
#   ./build.sh           EBOOT with the performance log        -> build-psp/debug/EBOOT.PBP
#   ./build.sh release   EBOOT without it, packaged            -> SDL_SOPWITH_YYYYMMDD/
#   ./build.sh all       as the first, plus the release folder, then the PRX is run through PSPLink
#   ./build.sh clean
#
# All commands share build-psp/, so each source is compiled once (see CMakeLists.txt).
# The PRX exists only for PSPLink. It is staged in SDL_SOPWITH_YYYYMMDD_PSPLINK/ and never put in the release.
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
BUILD="$ROOT/build-psp"
NAME="SDL_SOPWITH"

die() { printf '[error] %s\n' "$*" >&2; exit 1; }

build() {  # build <cmake targets...>
  if [[ -z "${PSPDEV:-}" ]]; then
    for c in "$HOME/pspdev" /usr/local/pspdev /opt/pspdev; do [[ -x "$c/bin/psp-gcc" ]] && PSPDEV="$c" && break; done
  fi
  [[ -n "${PSPDEV:-}" ]] || die "PSPDEV not found. Set PSPDEV or install pspdev."
  export PSPDEV PATH="$PSPDEV/bin:$PATH"
  cmake -S "$ROOT" -B "$BUILD" -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DPSP=ON
  cmake --build "$BUILD" --parallel "${JOBS:-$(nproc)}" --target "$@"
}

package() {  # package <EBOOT.PBP>
  local out="$ROOT/${NAME}_$(date +%Y%m%d)"
  (( ${#out} - ${#ROOT} - 1 <= 31 )) || die "release folder name is longer than 31 characters"
  rm -rf "$ROOT/$NAME"_[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]
  mkdir "$out"
  cp "$1" "$out/EBOOT.PBP"
  cp "$ROOT"/tools/release/{README.md,THIRD_PARTY_NOTICES.md} "$out/"
  cat "$ROOT"/tools/release/LICENSE-header.txt "$ROOT/COPYING.md" > "$out/LICENSE"
  echo "Release: $out"
}

case "${1:-}" in
  "")      build sopwith_debug ;;
  release) build sopwith_release
           package "$BUILD/release/EBOOT.PBP" ;;
  all)     build sopwith_debug sopwith_prx
           package "$BUILD/debug/EBOOT.PBP"
           SOPWITH_SKIP_BUILD=1 "$ROOT/tools/psplink/run.sh" ;;
  clean)   rm -rf "$BUILD" "$ROOT/$NAME"_[0-9]* ;;
  *)       die "usage: $0 [release|all|clean]" ;;
esac
