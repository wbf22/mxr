#!/usr/bin/env bash
#
# mxr dev helper: setup, configure, build, test and run.
#
# Usage:
#   ./dev.sh setup        install build dependencies for this platform
#   ./dev.sh build        configure (if needed) and build everything
#   ./dev.sh test         build and run the unit tests
#   ./dev.sh run          build and launch the app
#   ./dev.sh package [gen] build a Release package (.deb; DMG on macOS)
#   ./dev.sh clean        delete the build and build-release directories
#   ./dev.sh configure [extra cmake args...]
#
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$root/build"

need() {
  command -v "$1" >/dev/null 2>&1
}

install_macos_deps() {
  if ! need brew; then
    echo "error: Homebrew is required to install build dependencies." >&2
    echo "       install it from https://brew.sh and re-run './dev.sh setup'." >&2
    exit 1
  fi
  local pkgs=()
  need cmake      || pkgs+=(cmake)
  need ninja      || pkgs+=(ninja)
  need pkg-config || pkgs+=(pkg-config)
  brew list freetype >/dev/null 2>&1 || pkgs+=(freetype)
  if [ ${#pkgs[@]} -eq 0 ]; then
    echo "all Homebrew dependencies already installed"
  else
    echo "installing Homebrew packages: ${pkgs[*]}"
    brew install "${pkgs[@]}"
  fi
}

install_linux_deps() {
  local pkgs=()
  need cmake      || pkgs+=(cmake)
  need ninja      || pkgs+=(ninja-build)
  need pkg-config || pkgs+=(pkg-config)
  # GLFW's X11 backend needs these headers.
  [ -f /usr/include/X11/extensions/Xrandr.h ] ||
    pkgs+=(libxrandr-dev libxi-dev libxinerama-dev libxcursor-dev)
  if [ ${#pkgs[@]} -eq 0 ]; then
    echo "all system dependencies already installed"
    return
  fi
  echo "installing system packages: ${pkgs[*]}"
  if need apt-get; then
    sudo apt-get update && sudo apt-get install -y "${pkgs[@]}"
  else
    echo "error: no supported package manager; install manually: ${pkgs[*]}" >&2
    exit 1
  fi
}

setup() {
  case "$(uname -s)" in
    Darwin) install_macos_deps ;;
    Linux) install_linux_deps ;;
    *)
      echo "error: unsupported platform: $(uname -s)" >&2
      exit 1
      ;;
  esac
  # A build dir configured on another platform, or left half-written by a
  # failed configure, is unusable; drop it so the next configure starts clean.
  if [ -d "$build_dir" ]; then
    echo "removing stale $build_dir"
    rm -rf "$build_dir"
  fi
  echo "setup complete. run './dev.sh build' or './dev.sh run'."
}

check_tools() {
  if ! need cmake; then
    echo "error: cmake not found; run './dev.sh setup' first." >&2
    exit 1
  fi
  if ! need ninja; then
    echo "error: ninja not found; run './dev.sh setup' first." >&2
    exit 1
  fi
  if [ "$(uname -s)" = "Linux" ] && [ ! -f /usr/include/X11/extensions/Xrandr.h ]; then
    echo "warning: X11 dev headers not found; GLFW needs them to configure." >&2
    echo "         run './dev.sh setup' or install libxrandr-dev libxi-dev libxinerama-dev libxcursor-dev" >&2
  fi
}

configure() {
  check_tools
  cmake -S "$root" -B "$build_dir" -G Ninja "$@"
}

ensure_configured() {
  # A cache left by a failed configure (e.g. a missing generator) is unusable.
  if [ -f "$build_dir/CMakeCache.txt" ] &&
     grep -q "CMAKE_MAKE_PROGRAM-NOTFOUND" "$build_dir/CMakeCache.txt"; then
    echo "removing build directory from a failed configure"
    rm -rf "$build_dir"
  fi
  if [ ! -f "$build_dir/CMakeCache.txt" ]; then
    configure
  fi
}

case "${1:-build}" in
  setup)
    setup
    ;;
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
  package)
    check_tools
    pkg_dir="$root/build-release"
    pkg_generator="${2:-}"
    cmake -S "$root" -B "$pkg_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$pkg_dir"
    if [ -n "$pkg_generator" ]; then
      ( cd "$pkg_dir" && cpack -G "$pkg_generator" )
    else
      ( cd "$pkg_dir" && cpack )
    fi
    echo "package written to $pkg_dir"
    ;;
  clean)
    rm -rf "$build_dir" "$root/build-release"
    echo "removed $build_dir and $root/build-release"
    ;;
  configure|reconfigure)
    configure "${@:2}"
    ;;
  *)
    echo "usage: $0 [setup|build|test|run|package|clean|configure] [cmake args...]" >&2
    exit 2
    ;;
esac
