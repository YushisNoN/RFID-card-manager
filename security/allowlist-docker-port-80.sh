#!/usr/bin/env bash
set -euo pipefail

CHAIN="RFID_PORT80_ALLOWLIST"

if [[ $# -lt 1 ]]; then
  echo "Usage: sudo $0 <allowed-public-ip-or-cidr> [admin-ip-or-cidr ...]" >&2
  echo "Example: sudo $0 203.0.113.10/32 198.51.100.20/32" >&2
  exit 2
fi

if ! command -v iptables >/dev/null 2>&1; then
  echo "iptables is required on the Docker host" >&2
  exit 1
fi

if ! iptables -nL DOCKER-USER >/dev/null 2>&1; then
  echo "DOCKER-USER chain not found. Start Docker first and use Docker's iptables firewall backend." >&2
  exit 1
fi

# Validate all IPv4 addresses/CIDRs before touching the active firewall chain.
valid_ipv4_cidr() {
  local input="$1" address prefix octet
  local -a octets

  address="${input%%/*}"
  if [[ "$input" == */* ]]; then
    prefix="${input##*/}"
    [[ "$prefix" =~ ^[0-9]{1,2}$ ]] || return 1
    (( 10#$prefix <= 32 )) || return 1
  fi

  IFS='.' read -r -a octets <<< "$address"
  [[ ${#octets[@]} -eq 4 ]] || return 1
  for octet in "${octets[@]}"; do
    [[ "$octet" =~ ^[0-9]{1,3}$ ]] || return 1
    (( 10#$octet <= 255 )) || return 1
  done
}

for source in "$@"; do
  if ! valid_ipv4_cidr "$source"; then
    echo "Invalid IPv4 address/CIDR: $source" >&2
    exit 2
  fi
done

# The DROP rule is installed first. If adding an allow rule fails, the chain
# still fails closed instead of accidentally allowing every source.
iptables -N "$CHAIN" 2>/dev/null || true
iptables -F "$CHAIN"
iptables -A "$CHAIN" -p tcp -m conntrack --ctorigdstport 80 -j DROP

for source in "$@"; do
  iptables -I "$CHAIN" 1 -p tcp -m conntrack --ctorigdstport 80 -s "$source" -j ACCEPT
done

iptables -A "$CHAIN" -j RETURN
iptables -C DOCKER-USER -j "$CHAIN" 2>/dev/null || iptables -I DOCKER-USER 1 -j "$CHAIN"

echo "RFID server TCP/80 allowlist applied. Allowed sources: $*"
echo "To persist after reboot, install iptables-persistent and run: sudo netfilter-persistent save"
