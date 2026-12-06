#!/bin/bash
# Claude: make Ubuntu 26.04 (GNOME) on pipa look and feel like macOS Tahoe.
# Uses vinceliuice's MacTahoe GTK/Shell theme, MacTahoe icons + cursors, Inter font, a bottom macOS-style dock,
# window buttons on the left, centred new windows. Everything installs into your home folder.
# Run as your normal user (NOT with sudo; it asks for the password itself):
#   bash /mnt/esp/mac_look.sh          light (default)
#   bash /mnt/esp/mac_look.sh dark     dark
#   bash /mnt/esp/mac_look.sh undo     back to the Ubuntu look
# Log out and back in afterwards (needed for the top bar / shell theme).
set -u
MODE=${1:-light}
[ "$(id -u)" != 0 ] || { echo "Run WITHOUT sudo: bash $0 [light|dark|undo]"; exit 1; }
gs() { gsettings set "$@" 2>/dev/null || echo "  (skipped: $2 $3)"; }
DOCK=org.gnome.shell.extensions.dash-to-dock

if [ "$MODE" = undo ]; then
  for k in gtk-theme icon-theme cursor-theme font-name document-font-name color-scheme; do gsettings reset org.gnome.desktop.interface $k; done
  gsettings reset org.gnome.desktop.wm.preferences button-layout
  gsettings reset org.gnome.mutter center-new-windows
  gsettings reset org.gnome.shell.extensions.user-theme name 2>/dev/null
  gsettings reset-recursively $DOCK 2>/dev/null
  W=~/.cache/macify
  [ -d $W/MacTahoe-gtk-theme ] && (cd $W/MacTahoe-gtk-theme && ./install.sh -r && rm -rf ~/.config/gtk-4.0/gtk.css ~/.config/gtk-4.0/gtk-dark.css ~/.config/gtk-4.0/assets)
  echo "==== Back to the Ubuntu look. Log out and back in."; exit 0
fi
[ "$MODE" = light ] || [ "$MODE" = dark ] || { echo "usage: bash $0 [light|dark|undo]"; exit 1; }
C=$([ "$MODE" = dark ] && echo Dark || echo Light)

echo "==== 1/5 packages"
sudo apt-get update
sudo apt-get install -y git sassc libglib2.0-dev-bin libxml2-utils gnome-tweaks gnome-shell-extensions gnome-shell-extension-manager fonts-inter || { echo "STOPPED: apt failed (Wi-Fi on?)"; exit 1; }
sudo apt-get install -y gnome-shell-extension-blur-my-shell 2>/dev/null || echo "  (Blur my Shell not in apt - optional, can be added from Extension Manager)"

echo "==== 2/5 download themes"
W=~/.cache/macify; mkdir -p $W; cd $W || exit 1
for r in MacTahoe-gtk-theme MacTahoe-icon-theme; do
  if [ -d $r/.git ]; then git -C $r pull --ff-only; else git clone --depth=1 https://github.com/vinceliuice/$r.git; fi || { echo "STOPPED: could not download $r"; exit 1; }
done

echo "==== 3/5 install GTK + Shell theme (light and dark), libadwaita apps follow it"
(cd MacTahoe-gtk-theme && ./install.sh -c light -c dark && ./install.sh -l -c "$MODE") || { echo "STOPPED: theme install failed"; exit 1; }

echo "==== 4/5 install icons + cursors"
(cd MacTahoe-icon-theme && ./install.sh) || echo "  icon install reported a problem"
[ -d MacTahoe-icon-theme/cursors ] && (cd MacTahoe-icon-theme/cursors && ./install.sh) || echo "  (no cursor installer found)"

echo "==== 5/5 apply settings"
pick() { for d in "$@"; do for b in ~/.themes ~/.local/share/themes ~/.icons ~/.local/share/icons /usr/share/icons; do [ -d "$b/$d" ] && { echo "$d"; return; }; done; done; }
GTK=$(pick "MacTahoe-$C" "MacTahoe-${C,,}")
ICON=$([ "$MODE" = dark ] && pick MacTahoe-dark MacTahoe || pick MacTahoe)
CUR=$(pick MacTahoe-cursors)
echo "  gtk=$GTK icons=$ICON cursor=$CUR"
gnome-extensions enable user-theme@gnome-shell-extensions.gcampax.github.com 2>/dev/null || echo "  (User Themes extension: enable it in Extension Manager after logging back in)"
[ -n "$GTK" ] && gs org.gnome.desktop.interface gtk-theme "$GTK"
[ -n "$GTK" ] && gs org.gnome.shell.extensions.user-theme name "$GTK"
[ -n "$ICON" ] && gs org.gnome.desktop.interface icon-theme "$ICON"
[ -n "$CUR" ] && gs org.gnome.desktop.interface cursor-theme "$CUR"
gs org.gnome.desktop.interface color-scheme "$([ "$MODE" = dark ] && echo prefer-dark || echo prefer-light)"
gs org.gnome.desktop.interface font-name 'Inter 11'
gs org.gnome.desktop.interface document-font-name 'Inter 11'
gs org.gnome.desktop.wm.preferences button-layout 'close,minimize,maximize:appmenu'
gs org.gnome.mutter center-new-windows true
# macOS-style dock: bottom, centred, not full width, hides when a window covers it
gs $DOCK dock-position 'BOTTOM'
gs $DOCK extend-height false
gs $DOCK dock-fixed false
gs $DOCK autohide true
gs $DOCK intellihide true
gs $DOCK dash-max-icon-size 56
gs $DOCK show-trash true
gs $DOCK show-mounts false
gs $DOCK show-apps-at-top false
gs $DOCK click-action 'minimize-or-previews'
gs $DOCK custom-theme-shrink true
gs $DOCK running-indicator-style 'DOTS'
gs $DOCK transparency-mode 'DYNAMIC'
echo "==== done ($MODE). Log out and back in to see the full look."
echo "     Optional: in Extension Manager add 'Blur my Shell' and 'Logo Menu'."
