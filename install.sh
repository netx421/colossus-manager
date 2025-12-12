#!/usr/bin/env bash
set -euo pipefail

APP="manager"
DESKTOP="manager.desktop"

need() { command -v "$1" >/dev/null 2>&1 || { echo "Missing command: $1"; exit 1; }; }

detect_pm() {
  if command -v pacman >/dev/null 2>&1; then echo pacman; return; fi
  if command -v apt-get >/dev/null 2>&1; then echo apt; return; fi
  if command -v dnf >/dev/null 2>&1; then echo dnf; return; fi
  if command -v zypper >/dev/null 2>&1; then echo zypper; return; fi
  echo unknown
}

install_deps() {
  local pm; pm="$(detect_pm)"
  echo "==> Installing dependencies ($pm)"

  case "$pm" in
    pacman)
      sudo pacman -Syu --needed --noconfirm \
        base-devel pkgconf gtk3 glib2 gvfs udisks2 polkit xdg-utils
      # Optional, for SMB mounts:
      sudo pacman -S --needed --noconfirm gvfs-smb || true
      ;;
    apt)
      sudo apt-get update
      sudo apt-get install -y \
        build-essential make pkg-config \
        libgtk-3-dev libglib2.0-dev \
        gvfs udisks2 policykit-1 xdg-utils
      ;;
    dnf)
      sudo dnf install -y \
        gcc-c++ make pkgconf-pkg-config \
        gtk3-devel glib2-devel \
        gvfs udisks2 polkit xdg-utils
      ;;
    zypper)
      sudo zypper install -y \
        gcc-c++ make pkg-config \
        gtk3-devel glib2-devel \
        gvfs udisks2 polkit xdg-utils
      ;;
    *)
      echo "!! Unsupported package manager."
      echo "   Install manually: g++ make pkg-config gtk3 glib2 gvfs udisks2 polkit xdg-utils"
      ;;
  esac
}

main() {
  need make

  [[ -f "main.cpp" ]] || { echo "Run this from the repo root (where main.cpp is)."; exit 1; }
  [[ -f "$DESKTOP" ]] || { echo "Missing $DESKTOP in repo root."; exit 1; }

  install_deps

  echo "==> Building"
  make clean >/dev/null 2>&1 || true
  make

  echo "==> Installing to /usr/local"
  sudo install -m 0755 "./$APP" "/usr/local/bin/$APP"
  sudo install -m 0644 "./$DESKTOP" "/usr/local/share/applications/$DESKTOP"

  # Refresh desktop database (harmless if not present)
  if command -v update-desktop-database >/dev/null 2>&1; then
    sudo update-desktop-database /usr/local/share/applications >/dev/null 2>&1 || true
  fi

  echo "==> Done."
  echo "Launch from rofi/wofi/app menu: Manager"
  echo "Or run: manager"
}

main "$@"
