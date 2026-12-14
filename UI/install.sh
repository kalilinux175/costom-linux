#!/bin/sh
# Build and install HELM. Usage: ./install.sh [prefix]   (default /usr/local)
set -e
PREFIX="${1:-/usr/local}"
cd "$(dirname "$0")"

meson setup build --prefix="$PREFIX" --sysconfdir=/etc --reconfigure >/dev/null 2>&1 \
  || meson setup build --prefix="$PREFIX" --sysconfdir=/etc
ninja -C build

if [ -w "$PREFIX" ]; then
  ninja -C build install
else
  sudo ninja -C build install
fi

mkdir -p "$HOME/.config/helm"
if [ ! -e "$HOME/.config/helm/helm.conf" ]; then
  cp data/helm.conf "$HOME/.config/helm/helm.conf"
  echo "Wrote ~/.config/helm/helm.conf"
fi

echo
echo "Installed. Pick 'Helm' at your login screen, or run: helm"
echo "Some display managers only read /usr/share/wayland-sessions."
echo "If Helm is missing from the list: sudo cp data/helm.desktop /usr/share/wayland-sessions/"
