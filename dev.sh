#!/usr/bin/env bash
#
# mxr dev helper: configure, build, test and run.
#
# Usage:
#   ./dev.sh build        configure (if needed) and build everything
#   ./dev.sh test         build and run the unit tests
#   ./dev.sh run          build and launch the app
#   ./dev.sh clean        delete the build directory
#   ./dev.sh configure [extra cmake args...]
#
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$root/build"

check_x11_deps() {
  if [ "$(uname -s)" = "Linux" ] && [ ! -f /usr/include/X11/extensions/Xrandr.h ]; then
    echo "warning: X11 dev headers not found; GLFW needs them to configure." >&2
    echo "         sudo apt-get install libxrandr-dev libxi-dev libxinerama-dev libxcursor-dev" >&2
  fi
}

configure() {
  check_x11_deps
  cmake -S "$root" -B "$build_dir" -G Ninja "$@"
}

ensure_configured() {
  if [ ! -f "$build_dir/CMakeCache.txt" ]; then
    configure
  fi
}

case "${1:-build}" in
  build)
    ensure_configured
    cmake --build "$build_dir"
    ;;
  test)
    ensure_configured
    cmake --build "$build_dir"
    ctest --test-dir "$build_dir" --output-on-failure
    ;;
  run)
    ensure_configured
    cmake --build "$build_dir"
    exec "$build_dir/mxr"
    ;;
  clean)
    rm -rf "$build_dir"
    echo "removed $build_dir"
    ;;
  configure|reconfigure)
    configure "${@:2}"
    ;;
  *)
    echo "usage: $0 [build|test|run|clean|configure] [cmake args...]" >&2
    exit 2
    ;;
esac
