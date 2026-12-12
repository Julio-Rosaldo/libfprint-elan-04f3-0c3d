#!/bin/sh
set -eu

pam_file=/etc/pam.d/common-auth
backup_file=/etc/pam.d/common-auth.elanpress-backup

if [ "$(id -u)" -ne 0 ]; then
    echo "Run this script as root (for example: sudo sh $0)" >&2
    exit 1
fi
if [ ! -f "$pam_file" ]; then
    echo "Missing PAM file: $pam_file" >&2
    exit 1
fi
if ! grep -Eq '^[[:space:]]*auth[[:space:]].*pam_fprintd\.so' "$pam_file"; then
    echo "No active pam_fprintd auth rule found in $pam_file; enable the Ubuntu fprintd profile first" >&2
    exit 1
fi

if [ ! -e "$backup_file" ]; then
    cp -a "$pam_file" "$backup_file"
else
    echo "Preserving existing backup: $backup_file"
fi

tmp_file=$(mktemp "${pam_file}.elanpress.XXXXXX")
trap 'rm -f "$tmp_file"' EXIT HUP INT TERM
awk '
  /^[[:space:]]*auth[[:space:]].*pam_fprintd\.so/ {
    if ($0 ~ /max-tries=[^[:space:]]+/)
      sub(/max-tries=[^[:space:]]+/, "max-tries=3")
    else
      $0 = $0 " max-tries=3"
    if ($0 ~ /timeout=[^[:space:]]+/)
      sub(/timeout=[^[:space:]]+/, "timeout=30")
    else
      $0 = $0 " timeout=30"
  }
  { print }
' "$pam_file" > "$tmp_file"
chmod --reference="$pam_file" "$tmp_file"
chown --reference="$pam_file" "$tmp_file"
mv -f -- "$tmp_file" "$pam_file"
trap - EXIT HUP INT TERM

grep -E '^[[:space:]]*auth[[:space:]].*pam_fprintd\.so' "$pam_file"
