#!/usr/bin/env bash

# ==========================================================
# Moon Linux — Minimal Cybersecurity ISO Builder (Debian Base)
# ==========================================================

set -e

DISTRO_NAME="Moon Linux"
ISO_SLUG="Moon-Linux"
HOSTNAME="moon-linux"
TIMEZONE="Asia/Manila"
DEBIAN_RELEASE="bookworm"
ARCH="amd64"
BUILD_DIR="$HOME/moon_linux_build"

if [ "$EUID" -ne 0 ]; then
  echo "[!] Please run as root: sudo ./build_moon_linux.sh"
  exit 1
fi

echo "[*] Installing live-build and bootloader dependencies..."
apt-get update
apt-get install -y live-build debootstrap xorriso isolinux syslinux-efi grub-efi-amd64-bin

echo "[*] Setting up Moon Linux workspace at $BUILD_DIR..."
mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

lb clean --purge 2>/dev/null || true

echo "[*] Configuring minimal Debian $DEBIAN_RELEASE ($ARCH) with explicit bootloaders & timezone..."
lb config \
  --distribution "$DEBIAN_RELEASE" \
  --architectures "$ARCH" \
  --binary-images iso-hybrid \
  --bootloaders "syslinux grub-efi" \
  --uefi-secure-boot auto \
  --archive-areas "main contrib non-free non-free-firmware" \
  --bootappend-live "boot=live components hostname=$HOSTNAME username=moon timezone=$TIMEZONE quiet splash" \
  --bootappend-live-failsafe "boot=live components hostname=$HOSTNAME username=moon timezone=$TIMEZONE noapic nolapic" \
  --iso-application "$DISTRO_NAME" \
  --iso-volume "$ISO_SLUG" \
  --apt-recommends false

echo "[*] Customizing isolinux bootloader configuration..."
mkdir -p config/bootloaders/isolinux
if [ -d /usr/share/live/build/bootloaders/isolinux ]; then
  cp -r /usr/share/live/build/bootloaders/isolinux/* config/bootloaders/isolinux/
fi

cat << EOF > config/bootloaders/isolinux/isolinux.cfg
include menu.cfg
default vesamenu.c32
prompt 0
timeout 50

label moonlinux
  menu label ^Moon Linux 1.0 (Live)
  menu default
  kernel /live/vmlinuz
  append initrd=/live/initrd.img boot=live components hostname=$HOSTNAME username=moon timezone=$TIMEZONE quiet splash
EOF

echo "[*] Defining minimal package list (Login Greeter + System Control + Firefox + MPV)..."
mkdir -p config/package-lists

cat << 'EOF' > config/package-lists/moon-minimal.list.chroot
# Core System, Time & Networking
network-manager
wireless-tools
wpasupplicant
net-tools
iproute2
curl
wget
git
ca-certificates
openssh-client
tmux
nano
jq
tzdata
systemd-timesyncd
htop
pciutils
usbutils

# Browser & Media Loader
firefox-esr
mpv

# Python Runtime for Custom Tools
python3
python3-pip
python3-venv

# Lightweight Window Manager & Graphical Login Screen
xorg
openbox
obconf
lxterminal
lightdm
lightdm-gtk-greeter
tint2
EOF

echo "[*] Creating chroot hook for root/user credentials and system permissions..."
mkdir -p config/hooks/live

cat << 'EOF' > config/hooks/live/01-moon-accounts.hook.chroot
#!/bin/bash
set -e

# Set root password to 'moon' for full root login access
echo "root:moon" | chpasswd

# Ensure 'moon' user exists with password 'live' and belongs to sudo/netdev/adm
if id "moon" &>/dev/null; then
  echo "moon:live" | chpasswd
  usermod -aG sudo,netdev,adm,video,audio moon || true
fi

# Copy Openbox autostart & Desktop shortcuts to /root as well so logging in as root gets the full UI
mkdir -p /root/.config/openbox /root/Desktop
if [ -f /etc/skel/.config/openbox/autostart ]; then
  cp /etc/skel/.config/openbox/autostart /root/.config/openbox/autostart
fi
if [ -d /etc/skel/Desktop ]; then
  cp -r /etc/skel/Desktop/* /root/Desktop/ 2>/dev/null || true
fi

# Enable systemd services
systemctl enable NetworkManager || true
systemctl enable systemd-timesyncd || true
systemctl enable lightdm || true
EOF
chmod +x config/hooks/live/01-moon-accounts.hook.chroot

echo "[*] Creating Moon Linux directory structure, Login Page, and /root/MoonLinux..."
CHROOT="config/includes.chroot"

mkdir -p "$CHROOT/root/MoonLinux/boot4"
mkdir -p "$CHROOT/root/MoonLinux/data"
mkdir -p "$CHROOT/root/MoonLinux/tools"
mkdir -p "$CHROOT/root/MoonLinux/ui"
mkdir -p "$CHROOT/root/MoonLinux/logs"
mkdir -p "$CHROOT/usr/local/bin"
mkdir -p "$CHROOT/usr/share/applications"
mkdir -p "$CHROOT/etc/skel/.config/openbox"
mkdir -p "$CHROOT/etc/skel/Desktop"
mkdir -p "$CHROOT/etc/sudoers.d"
mkdir -p "$CHROOT/etc/lightdm"

echo "$HOSTNAME" > "$CHROOT/etc/hostname"
echo "moon ALL=(ALL:ALL) NOPASSWD: ALL" > "$CHROOT/etc/sudoers.d/moon-nopasswd"
chmod 0440 "$CHROOT/etc/sudoers.d/moon-nopasswd"

# ==========================================================
# Graphical Login Screen Configuration (LightDM)
# ==========================================================
cat << 'EOF' > "$CHROOT/etc/lightdm/lightdm.conf"
[Seat:*]
greeter-session=lightdm-gtk-greeter
greeter-hide-users=false
greeter-show-manual-login=true
allow-guest=false
user-session=openbox
EOF

cat << 'EOF' > "$CHROOT/etc/lightdm/lightdm-gtk-greeter.conf"
[greeter]
background=#0b0f19
theme-name=Adwaita-dark
icon-theme-name=Adwaita
font-name=Sans Bold 11
show-clock=true
clock-format=%Y-%m-%d  %H:%M:%S
indicators=~host;~spacer;~clock;~spacer;~session;~power
position=50%,center 50%,center
default-user-image=#avatar-default
EOF

cat << 'EOF' > "$CHROOT/etc/os-release"
PRETTY_NAME="Moon Linux 1.0 (Debian Bookworm)"
NAME="Moon Linux"
VERSION_ID="1.0"
VERSION="1.0"
ID=moonlinux
ID_LIKE=debian
EOF

cat << 'EOF' > "$CHROOT/etc/motd"

   __  ___                    __    _                 
  /  |/  /___  ____  ____    / /   (_)___  __  ___  __
 / /|_/ / __ \/ __ \/ __ \  / /   / / __ \/ / / / |/_/
/ /  / / /_/ / /_/ / / / / / /___/ / / / / /_/ />  <  
/_/  /_/\____/\____/_/ /_/ /_____/_/_/ /_/\__,_/_/|_|  
                                                       
  Lightweight Cybersecurity OS | Workspace: /root/MoonLinux
  Login: root / moon  OR  moon / live | Run: moon-app

EOF

# ==========================================================
# Boot4 MP4 Loader Setup (/root/MoonLinux/boot4)
# ==========================================================
cat << 'EOF' > "$CHROOT/root/MoonLinux/boot4/loader.conf"
LOADER_VIDEO="/root/MoonLinux/boot4/default_loader.mp4"
LOOP_VIDEO="no"
MUTE_AUDIO="no"
EOF

cat << 'EOF' > "$CHROOT/root/MoonLinux/boot4/README.txt"
Place your loader .mp4 video here:
  /root/MoonLinux/boot4/default_loader.mp4

If default_loader.mp4 is not present, boot4_player.sh will pick the first .mp4 file in /root/MoonLinux/boot4.
Edit loader.conf in this folder to change LOADER_VIDEO, LOOP_VIDEO, or MUTE_AUDIO.
EOF

cat << 'EOF' > "$CHROOT/root/MoonLinux/ui/boot4_player.sh"
#!/usr/bin/env bash

BOOT4_DIR="/root/MoonLinux/boot4"
CONF_FILE="$BOOT4_DIR/loader.conf"
DEFAULT_MP4="$BOOT4_DIR/default_loader.mp4"

LOADER_VIDEO="$DEFAULT_MP4"
LOOP_VIDEO="no"
MUTE_AUDIO="no"

if [ -f "$CONF_FILE" ]; then
  # shellcheck disable=SC1090
  source "$CONF_FILE"
fi

TARGET_VIDEO=""
if [ -n "$LOADER_VIDEO" ] && [ -f "$LOADER_VIDEO" ]; then
  TARGET_VIDEO="$LOADER_VIDEO"
elif [ -f "$DEFAULT_MP4" ]; then
  TARGET_VIDEO="$DEFAULT_MP4"
else
  TARGET_VIDEO=$(find "$BOOT4_DIR" -maxdepth 1 -type f -iname "*.mp4" | sort | head -n 1)
fi

if [ -z "$TARGET_VIDEO" ] || [ ! -f "$TARGET_VIDEO" ]; then
  exit 0
fi

MPV_ARGS=(
  --fs
  --no-border
  --ontop
  --keep-open=no
  --osd-level=0
  --msg-level=all=no
)

if [ "$LOOP_VIDEO" = "yes" ]; then
  MPV_ARGS+=(--loop-file=inf)
fi

if [ "$MUTE_AUDIO" = "yes" ]; then
  MPV_ARGS+=(--mute=yes)
fi

exec mpv "${MPV_ARGS[@]}" "$TARGET_VIDEO"
EOF
chmod +x "$CHROOT/root/MoonLinux/ui/boot4_player.sh"

cat << 'EOF' > "$CHROOT/usr/local/bin/moon-boot4"
#!/usr/bin/env bash
exec sudo /root/MoonLinux/ui/boot4_player.sh "$@"
EOF
chmod +x "$CHROOT/usr/local/bin/moon-boot4"

# ==========================================================
# Data Store (/root/MoonLinux/data)
# ==========================================================
cat << 'EOF' > "$CHROOT/root/MoonLinux/data/config.json"
{
  "os_name": "Moon Linux",
  "version": "1.0",
  "workspace": "/root/MoonLinux",
  "boot4_dir": "/root/MoonLinux/boot4",
  "data_dir": "/root/MoonLinux/data",
  "tools_dir": "/root/MoonLinux/tools",
  "theme": "dark-cyber"
}
EOF

cat << 'EOF' > "$CHROOT/root/MoonLinux/data/notes.db"
# Moon Linux Local Data Store
# Format: TIMESTAMP | CATEGORY | ENTRY
2026-01-01 00:00:00 | SYSTEM | Moon Linux initialized with zero pre-installed bloat.
EOF

# ==========================================================
# Moon Linux Terminal UI + Full System Control
# ==========================================================
cat << 'EOF' > "$CHROOT/root/MoonLinux/ui/moon_ui.sh"
#!/usr/bin/env bash

BASE_DIR="/root/MoonLinux"
DATA_FILE="$BASE_DIR/data/notes.db"
TOOLS_DIR="$BASE_DIR/tools"
LOG_FILE="$BASE_DIR/logs/session.log"
BOOT4_DIR="$BASE_DIR/boot4"

CYAN='\033[1;36m'
BLUE='\033[1;34m'
RED='\033[1;31m'
GREEN='\033[1;32m'
YELLOW='\033[1;33m'
GRAY='\033[0;37m'
NC='\033[0m'

mkdir -p "$BASE_DIR/data" "$TOOLS_DIR" "$BASE_DIR/logs" "$BOOT4_DIR"
touch "$DATA_FILE" "$LOG_FILE"

draw_header() {
    clear
    echo -e "${BLUE}================================================================${NC}"
    echo -e "${CYAN}   __  ___                    __    _                 ${NC}"
    echo -e "${CYAN}  /  |/  /___  ____  ____    / /   (_)___  __  ___  __${NC}"
    echo -e "${CYAN} / /|_/ / __ \/ __ \/ __ \  / /   / / __ \/ / / / |/_/${NC}"
    echo -e "${CYAN}/ /  / / /_/ / /_/ / / / / / /___/ / / / / /_/ />  <  ${NC}"
    echo -e "${CYAN}/_/  /_/\____/\____/_/ /_/ /_____/_/_/ /_/\__,_/_/|_|  ${NC}"
    echo -e "${BLUE}================================================================${NC}"
    echo -e " ${GRAY}User:${NC} $(whoami)@$(hostname)   ${GRAY}IP:${NC} $(hostname -I | awk '{print $1}')   ${GRAY}Time:${NC} $(date '+%Y-%m-%d %H:%M:%S %Z')"
    echo -e " ${GRAY}Store:${NC} $BASE_DIR/data   ${GRAY}Boot4:${NC} $BOOT4_DIR"
    echo -e "${BLUE}----------------------------------------------------------------${NC}"
}

store_data() {
    echo ""
    read -rp "Enter Category (e.g., TARGET, SCAN, NOTE): " category
    read -rp "Enter Data / Value to store: " entry
    if [ -n "$entry" ]; then
        timestamp=$(date '+%Y-%m-%d %H:%M:%S')
        echo "$timestamp | ${category^^} | $entry" >> "$DATA_FILE"
        echo "$timestamp - Saved entry under [${category^^}]" >> "$LOG_FILE"
        echo -e "${GREEN}[+] Data saved to $DATA_FILE${NC}"
    else
        echo -e "${RED}[!] Empty entry discarded.${NC}"
    fi
    sleep 1
}

get_data() {
    echo ""
    echo -e "${CYAN}--- Stored Data ($DATA_FILE) ---${NC}"
    if [ -s "$DATA_FILE" ]; then
        cat "$DATA_FILE"
    else
        echo "No records found."
    fi
    echo -e "${CYAN}------------------------------------------------${NC}"
    read -rp "Filter by keyword (or press Enter to return): " query
    if [ -n "$query" ]; then
        echo -e "\n${GREEN}Search Results for '$query':${NC}"
        grep -i "$query" "$DATA_FILE" || echo "No matches."
        echo ""
        read -rp "Press Enter to continue..."
    fi
}

list_and_run_tools() {
    echo ""
    echo -e "${CYAN}--- Custom Tools in $TOOLS_DIR ---${NC}"
    ls -1 "$TOOLS_DIR"
    echo -e "${CYAN}-------------------------------------------${NC}"
    read -rp "Enter script filename to execute (or Enter to cancel): " tool_name
    if [ -n "$tool_name" ] && [ -f "$TOOLS_DIR/$tool_name" ]; then
        chmod +x "$TOOLS_DIR/$tool_name"
        echo -e "${GREEN}[*] Launching $tool_name...${NC}\n"
        "$TOOLS_DIR/$tool_name"
        echo ""
        read -rp "Execution finished. Press Enter to return..."
    elif [ -n "$tool_name" ]; then
        echo -e "${RED}[!] Tool not found in $TOOLS_DIR${NC}"
        sleep 1
    fi
}

system_full_control() {
    while true; do
        draw_header
        echo -e " ${YELLOW}=== SYSTEM FULL CONTROL (ROOT PRIVILEGES) ===${NC}"
        echo -e "  ${CYAN}[1]${NC} Network & Wi-Fi Manager  (Scan & connect Wi-Fi via nmcli)"
        echo -e "  ${CYAN}[2]${NC} Systemd Service Control  (Start / Stop / Restart services)"
        echo -e "  ${CYAN}[3]${NC} Live Process Monitor     (Launch htop task manager)"
        echo -e "  ${CYAN}[4]${NC} Disk & Hardware Info     (lsblk, lspci, lsusb)"
        echo -e "  ${CYAN}[5]${NC} Change Account Passwords (Update root or moon password)"
        echo -e "  ${CYAN}[6]${NC} Lock Screen              (Return to Moon Linux Login Page)"
        echo -e "  ${YELLOW}[7]${NC} Reboot System"
        echo -e "  ${RED}[8]${NC} Shutdown System"
        echo -e "  ${GRAY}[0]${NC} Back to Main Menu"
        echo -e "${BLUE}----------------------------------------------------------------${NC}"
        read -rp "root@moon-control > " sys_choice

        case "$sys_choice" in
            1)
                echo ""
                nmcli device status
                echo ""
                nmcli device wifi list 2>/dev/null || true
                echo ""
                read -rp "Enter Wi-Fi SSID to connect (or Enter to skip): " ssid
                if [ -n "$ssid" ]; then
                    read -rsp "Enter Wi-Fi Password: " wifi_pass
                    echo ""
                    nmcli device wifi connect "$ssid" password "$wifi_pass" || true
                    read -rp "Press Enter to continue..."
                fi
                ;;
            2)
                echo ""
                systemctl list-units --type=service --state=running --no-pager | head -n 20
                echo ""
                read -rp "Service name (e.g., ssh, NetworkManager): " svc
                if [ -n "$svc" ]; then
                    read -rp "Action [start|stop|restart|status]: " act
                    systemctl "$act" "$svc" --no-pager || true
                    read -rp "Press Enter to continue..."
                fi
                ;;
            3)
                htop
                ;;
            4)
                echo ""
                echo -e "${CYAN}--- Block Devices ---${NC}"
                lsblk
                echo -e "\n${CYAN}--- USB Devices ---${NC}"
                lsusb 2>/dev/null || true
                echo ""
                read -rp "Press Enter to continue..."
                ;;
            5)
                echo ""
                read -rp "Target username (root or moon): " target_user
                if [ "$target_user" = "root" ] || [ "$target_user" = "moon" ]; then
                    passwd "$target_user"
                else
                    echo -e "${RED}[!] Invalid user.${NC}"
                fi
                sleep 1
                ;;
            6)
                dm-tool switch-to-greeter 2>/dev/null || loginctl lock-session
                ;;
            7)
                reboot
                ;;
            8)
                poweroff
                ;;
            0)
                break
                ;;
            *)
                echo -e "${RED}[!] Invalid option${NC}"
                sleep 1
                ;;
        esac
    done
}

while true; do
    draw_header
    echo -e "  ${CYAN}[1]${NC} Store Data          (Save target/scan notes to /root/MoonLinux/data)"
    echo -e "  ${CYAN}[2]${NC} Get / Query Data    (View or search stored records)"
    echo -e "  ${CYAN}[3]${NC} Custom Tools        (List & run scripts in /root/MoonLinux/tools)"
    echo -e "  ${CYAN}[4]${NC} Open Root Shell     (Drop into /root/MoonLinux bash terminal)"
    echo -e "  ${CYAN}[5]${NC} System & Time       (Check clock, NTP sync, memory & network)"
    echo -e "  ${CYAN}[6]${NC} Boot4 MP4 Loader    (Play default loader video from /root/MoonLinux/boot4)"
    echo -e "  ${CYAN}[7]${NC} Launch Firefox ESR  (Open Firefox browser window)"
    echo -e "  ${CYAN}[8]${NC} New Terminal Window (Open a separate lxterminal window)"
    echo -e "  ${YELLOW}[9]${NC} System Full Control (Power, Services, Wi-Fi, Hardware & Lock)"
    echo -e "  ${RED}[0]${NC} Exit App"
    echo -e "${BLUE}----------------------------------------------------------------${NC}"
    read -rp "moon@linux > " choice

    case "$choice" in
        1) store_data ;;
        2) get_data ;;
        3) list_and_run_tools ;;
        4) cd "$BASE_DIR" && bash ;;
        5)
            echo ""
            timedatectl status 2>/dev/null || date
            echo ""
            free -h
            echo ""
            ip -brief a
            echo ""
            read -rp "Press Enter to continue..."
            ;;
        6)
            /root/MoonLinux/ui/boot4_player.sh
            ;;
        7)
            DISPLAY=:0 setsid firefox-esr >/dev/null 2>&1 < /dev/null &
            echo -e "${GREEN}[*] Launching Firefox ESR...${NC}"
            sleep 1
            ;;
        8)
            DISPLAY=:0 setsid lxterminal >/dev/null 2>&1 < /dev/null &
            echo -e "${GREEN}[*] Opening new terminal window...${NC}"
            sleep 1
            ;;
        9)
            system_full_control
            ;;
        0) exit 0 ;;
        *) echo -e "${RED}[!] Invalid option${NC}"; sleep 1 ;;
    esac
done
EOF
chmod +x "$CHROOT/root/MoonLinux/ui/moon_ui.sh"

cat << 'EOF' > "$CHROOT/root/MoonLinux/tools/sample_recon.sh"
#!/usr/bin/env bash
echo "[*] Sample Moon Linux Recon Script"
echo "[*] Active Network Interfaces:"
ip -brief addr
EOF
chmod +x "$CHROOT/root/MoonLinux/tools/sample_recon.sh"

cat << 'EOF' > "$CHROOT/usr/local/bin/moon-app"
#!/usr/bin/env bash
exec sudo /root/MoonLinux/ui/moon_ui.sh "$@"
EOF
chmod +x "$CHROOT/usr/local/bin/moon-app"

cat << 'EOF' > "$CHROOT/usr/share/applications/moon-linux-app.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Moon Linux Console
Comment=Custom Moon Linux Data Store & Toolkit UI
Exec=lxterminal --title="Moon Linux Console" -e "moon-app"
Icon=utilities-terminal
Terminal=false
Categories=System;Security;Utility;
EOF
chmod +x "$CHROOT/usr/share/applications/moon-linux-app.desktop"

cat << 'EOF' > "$CHROOT/usr/share/applications/moon-firefox.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Firefox ESR
Comment=Web Browser on Moon Linux
Exec=firefox-esr
Icon=firefox-esr
Terminal=false
Categories=Network;WebBrowser;
EOF
chmod +x "$CHROOT/usr/share/applications/moon-firefox.desktop"

cp "$CHROOT/usr/share/applications/moon-linux-app.desktop" "$CHROOT/etc/skel/Desktop/"
cp "$CHROOT/usr/share/applications/moon-firefox.desktop" "$CHROOT/etc/skel/Desktop/"

cat << 'EOF' > "$CHROOT/etc/skel/.config/openbox/autostart"
xsetroot -solid "#0b0f19" &
tint2 &
/root/MoonLinux/ui/boot4_player.sh
lxterminal --title="Moon Linux Console" --geometry=95x30 -e "moon-app" &
EOF

echo "[*] Compiling $DISTRO_NAME ISO..."
lb build

if [ -f "live-image-$ARCH.hybrid.iso" ]; then
  mv "live-image-$ARCH.hybrid.iso" "$BUILD_DIR/${ISO_SLUG}-${ARCH}.iso"
  echo "[+] SUCCESS! Moon Linux ISO created at:"
  echo "    $BUILD_DIR/${ISO_SLUG}-${ARCH}.iso"
else
  echo "[!] Build failed. Check $BUILD_DIR/build.log for details."
  exit 1
fi
