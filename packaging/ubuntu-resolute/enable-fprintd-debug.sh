#!/bin/sh
set -eu

dropin_dir=/etc/systemd/system/fprintd.service.d
dropin_file=$dropin_dir/elanpress-debug.conf

if [ -e "$dropin_file" ]; then
    echo "Refusing to overwrite existing drop-in: $dropin_file" >&2
    exit 1
fi

mkdir -p "$dropin_dir"
cat > "$dropin_file" <<'EOF'
[Service]
Environment=G_MESSAGES_DEBUG=all
EOF

systemctl daemon-reload
systemctl try-restart fprintd.service
systemctl show fprintd.service -p DropInPaths -p Environment --no-pager
