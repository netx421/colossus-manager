#!/usr/bin/env bash
set -e

# Build artifact name from Makefile
BIN_BUILD="manager"
# Name of the installed executable
BIN_INSTALL="manager"
# Desktop entry filename (repo root)
DESKTOP_FILE="manager.desktop"

echo "[CM-010] INITIALIZING INSTALLATION SEQUENCE..."
sleep 1

# --------------------------------------------------------------------
#  PACKAGE ACQUISITION
# --------------------------------------------------------------------
echo "[CM-010] DETECTING HOST DISTRIBUTION..."

if command -v pacman &>/dev/null; then
    echo "[CM-010] ARCH LINUX / MANJARO DETECTED"
    sudo pacman -S --needed --noconfirm \
        base-devel \
        gtk3 \
        glib2 \
        gvfs \
        udisks2 \
        polkit \
        xdg-utils \
        pkgconf

    # Optional: SMB mounts (safe if missing)
    sudo pacman -S --needed --noconfirm gvfs-smb || true

elif command -v apt &>/dev/null; then
    echo "[CM-010] DEBIAN / UBUNTU / LINUX MINT DETECTED"
    sudo apt update
    sudo apt install -y \
        build-essential \
        make \
        pkg-config \
        libgtk-3-dev \
        libglib2.0-dev \
        gvfs \
        udisks2 \
        policykit-1 \
        xdg-utils

elif command -v dnf &>/dev/null; then
    echo "[CM-010] FEDORA DETECTED"
    sudo dnf install -y \
        gcc-c++ \
        make \
        pkgconf-pkg-config \
        gtk3-devel \
        glib2-devel \
        gvfs \
        udisks2 \
        polkit \
        xdg-utils

elif command -v zypper &>/dev/null; then
    echo "[CM-010] OPENSUSE DETECTED"
    sudo zypper install -y \
        gcc-c++ \
        make \
        pkg-config \
        gtk3-devel \
        glib2-devel \
        gvfs \
        udisks2 \
        polkit \
        xdg-utils

else
    echo "[CM-010] ERROR: Unsupported Linux distribution."
    echo "Install the following dependencies manually:"
    echo "    GTK3, GLib/GIO, gvfs, udisks2, polkit, xdg-utils, pkg-config, C++ build tools"
    exit 1
fi

echo "[CM-010] SYSTEM DEPENDENCIES VERIFIED."

# --------------------------------------------------------------------
#  BUILD PROCESS
# --------------------------------------------------------------------
echo "[CM-010] COMMENCING BUILD OF FILE MANAGEMENT NODE..."

make clean || true
make

if [ ! -f "$BIN_BUILD" ]; then
    echo "[CM-010] ERROR: Build failed. Binary '$BIN_BUILD' not found."
    exit 1
fi

echo "[CM-010] BUILD SUCCESSFUL. BINARY READY: $BIN_BUILD"

# --------------------------------------------------------------------
#  INSTALLATION PROCEDURE
# --------------------------------------------------------------------
echo "[CM-010] INSTALLING SYSTEM FILES..."

# Install executable
sudo cp "$BIN_BUILD" /usr/local/bin/"$BIN_INSTALL"
sudo chmod +x /usr/local/bin/"$BIN_INSTALL"

# Install .desktop entry for drun / app menus
# Use /usr/share/applications (most universal and matches your NAN approach)
if [ -f "$DESKTOP_FILE" ]; then
    echo "[CM-010] INSTALLING DESKTOP ENTRY..."
    sudo mkdir -p /usr/share/applications
    sudo cp "$DESKTOP_FILE" /usr/share/applications/manager.desktop
else
    echo "[CM-010] WARNING: $DESKTOP_FILE not found; skipping desktop entry install."
fi

# Refresh desktop database if available
if command -v update-desktop-database &>/dev/null; then
    sudo update-desktop-database /usr/share/applications >/dev/null 2>&1 || true
fi

echo "[CM-010] INSTALLATION COMPLETE."
echo "[CM-010] EXECUTABLE:     /usr/local/bin/$BIN_INSTALL"
echo "[CM-010] DESKTOP ENTRY:  /usr/share/applications/manager.desktop"
echo "[CM-010] YOU MAY NOW LAUNCH VIA: 'manager' or from drun/app menu as 'Manager'."
echo "[CM-010] END OF LINE."
