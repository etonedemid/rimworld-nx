#!/bin/bash
# make-icon.sh OUT.jpg: the program's icon, cut from the picture of the game in your own Steam library. The picture belongs to Ludeon.
S=${STEAM:-$HOME/.local/share/Steam}/appcache/librarycache/294100
P=$(ls "$S"/*/library_capsule.jpg "$S"/library_600x900.jpg 2>/dev/null | head -1); [ -n "$P" ] || { echo "no picture of the game in $S"; exit 1; }
W=$(identify -format %w "$P")
magick "$P" -gravity ${GRAVITY:-center} -crop ${W}x${W}+0+0 +repage -resize 256x256 -strip -interlace none -sampling-factor 4:2:0 -quality 92 "$1"
