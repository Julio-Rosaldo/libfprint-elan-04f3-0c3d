#!/bin/sh
set -eu

pam_file=/etc/pam.d/common-auth
backup_file=/etc/pam.d/common-auth.elanpress-backup

if [ ! -f "$pam_file" ]; then
    echo "Missing PAM file: $pam_file" >&2
    exit 1
fi

if grep -Eq 'pam_fprintd\.so.*timeout=30([[:space:]]|$)' "$pam_file"; then
    echo "pam_fprintd timeout is already 30 seconds"
    exit 0
fi

if ! grep -Eq 'pam_fprintd\.so.*timeout=10([[:space:]]|$)' "$pam_file"; then
    echo "Expected pam_fprintd timeout=10 entry was not found; no changes made" >&2
    exit 1
fi

if [ ! -e "$backup_file" ]; then
    cp -a "$pam_file" "$backup_file"
else
    echo "Preserving existing backup: $backup_file"
fi

sed -i '/pam_fprintd\.so/ s/timeout=10/timeout=30/' "$pam_file"
grep -E 'pam_fprintd\.so' "$pam_file"
