#!/bin/sh
# What litekernx-failed.service writes on the screen.
printf '\033[2J\033[H'
cat <<'EOF'

  LiteKern X couldn't start.

  Switch the computer off and on again. If this comes back, take a photo of
  this screen. A USB stick can be flashed again (that erases what's on it).

  What it last said:

EOF
journalctl -u litekernx -b --no-pager -o cat -n 20 2>/dev/null | cut -c1-76 | sed 's/^/  /'
