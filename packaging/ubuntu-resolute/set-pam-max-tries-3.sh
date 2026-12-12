#!/bin/sh
set -eu

pam_file=/etc/pam.d/common-auth
backup_file=/etc/pam.d/common-auth.elanpress-maxtries-backup

if [ ! -f "$pam_file" ]; then
    echo "Missing PAM file: $pam_file" >&2
    exit 1
fi

if grep -Eq 'pam_fprintd\.so.*max-tries=3([[:space:]]|$)' "$pam_file"; then
    echo "pam_fprintd max-tries is already 3"
    exit 0
fi

if ! grep -Eq 'pam_fprintd\.so.*max-tries=1([[:space:]]|$)' "$pam_file"; then
    echo "Expected pam_fprintd max-tries=1 entry was not found; no changes made" >&2
    exit 1
fi

if [ ! -e "$backup_file" ]; then
    cp -a "$pam_file" "$backup_file"
else
    echo "Preserving existing backup: $backup_file"
fi

sed -i '/pam_fprintd\.so/ s/max-tries=1/max-tries=3/' "$pam_file"
grep -E 'pam_fprintd\.so' "$pam_file"
