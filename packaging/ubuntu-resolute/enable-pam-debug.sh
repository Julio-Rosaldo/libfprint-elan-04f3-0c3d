#!/bin/sh
set -eu

pam_file=/etc/pam.d/common-auth
backup_file=/etc/pam.d/common-auth.elanpress-debug-backup

if [ ! -f "$pam_file" ]; then
    echo "Missing PAM file: $pam_file" >&2
    exit 1
fi

if grep -Eq 'pam_fprintd\.so.*debug=on' "$pam_file"; then
    echo "pam_fprintd debug logging is already enabled"
    exit 0
fi

if ! grep -Eq 'pam_fprintd\.so.*timeout=30([[:space:]]|$)' "$pam_file"; then
    echo "Expected pam_fprintd timeout=30 entry was not found; no changes made" >&2
    exit 1
fi

if [ ! -e "$backup_file" ]; then
    cp -a "$pam_file" "$backup_file"
else
    echo "Preserving existing backup: $backup_file"
fi

sed -i '/pam_fprintd\.so/ { s/[[:space:]]*# debug$//; s/$/ debug=on/; }' "$pam_file"
grep -E 'pam_fprintd\.so' "$pam_file"
