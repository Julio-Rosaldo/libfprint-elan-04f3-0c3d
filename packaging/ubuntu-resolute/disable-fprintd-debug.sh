#!/bin/sh
set -eu

dropin_file=/etc/systemd/system/fprintd.service.d/elanpress-debug.conf

if [ -e "$dropin_file" ]; then
    rm "$dropin_file"
    rmdir "${dropin_file%/*}" 2>/dev/null || true
fi

systemctl daemon-reload
systemctl try-restart fprintd.service
systemctl show fprintd.service -p DropInPaths -p Environment --no-pager
