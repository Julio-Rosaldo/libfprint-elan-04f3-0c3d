#!/bin/sh
set -eu

pam_file=/etc/pam.d/common-auth
backup_file=/etc/pam.d/common-auth.elanpress-debug-on-backup

if [ ! -f "$pam_file" ]; then
    echo "Missing PAM file: $pam_file" >&2
    exit 1
fi

if ! grep -Eq 'pam_fprintd\.so.*debug=on' "$pam_file"; then
    echo "pam_fprintd debug logging is not enabled"
    exit 0
fi

if [ ! -e "$backup_file" ]; then
    cp -a "$pam_file" "$backup_file"
fi

sed -i '/pam_fprintd\.so/ s/[[:space:]]debug=on//' "$pam_file"
grep -E 'pam_fprintd\.so' "$pam_file"
