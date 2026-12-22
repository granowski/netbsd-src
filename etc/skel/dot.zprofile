#   $BlueberryBSD: dot.zprofile, v1.0 2026/12/22 05:01:00 granowski $

# ~/.zprofile: executed by Zsh for login shells.
export PATH="/sbin:/usr/sbin:/bin:/usr/bin:/usr/pkg/sbin:/usr/pkg/bin:/usr/X11R7/bin:/usr/local/sbin:/usr/local/bin:$HOME/bin"

export EDITOR="vi"
export PAGER="less"
export BLOCKSIZE="K"

# Ensure XDG directories exist for desktop/Wayland/X11 tools
export XDG_CONFIG_HOME="$HOME/.config"
export XDG_DATA_HOME="$HOME/.local/share"
export XDG_CACHE_HOME="$HOME/.cache"
