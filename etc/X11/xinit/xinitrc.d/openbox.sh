#!/bin/sh
#
# Start openbox as the default window manager when it is installed.
# Otherwise return, and the ctwm launch at the end of xinitrc runs.

if command -v openbox >/dev/null 2>&1; then
	if command -v xsetwallpaper >/dev/null 2>&1 && [ -f /usr/share/backgrounds/blueberry.png ]; then
		xsetwallpaper /usr/share/backgrounds/blueberry.png
	fi
	exec openbox
fi
