# The guest's NAT network: its address, default route and DNS servers come
# from the Mac's DHCP server (VZNATNetworkDeviceAttachment) and follow it while
# the VM runs.
#
# The Mac's shared NAT network can be created again under another subnet
# (192.168.64.0/24, 192.168.65.0/24, ... in /var/db/dhcpd_leases) while this
# VM runs, and its leases last an hour. A lease taken once at boot then names a
# router and DNS server that no longer exist, and every name lookup fails until
# the VM restarts. So udhcpc keeps the lease (renewing it), and a watch asks
# for a new one as soon as the router stops answering ARP.
#
#   network.sh up RUN EVENT       first lease (waits for it), then the watch in the background
#   network.sh event RUN STAGE    udhcpc's script (EVENT runs this with RUN=/run)
#
# RUN holds resolv.conf (/etc/resolv.conf links to RUN/resolv.conf), the
# router and udhcpc's pid. resolv.conf is rewritten in place, and only when its
# text changes: sandboxes bind the file itself (bubblewrap --ro-bind), so a new
# inode would stay invisible to them.
set -u
action=${1:?action}
run=${2:?run folder}
interface=${interface:-eth0}

lease() {
  # Stays in the foreground until it has a lease, then keeps it in the
  # background (-t 0: ask until a server answers).
  udhcpc -i "$interface" -s "$1" -t 0 -p "$run/udhcpc.pid"
}

case "$action" in
  up)
    event=${3:?event script}
    lease "$event" || echo "network: udhcpc failed; Nix downloads will fail"
    (
      while :; do
        sleep 10
        router=$(cat "$run/router" 2>/dev/null) || continue
        arping -q -f -c 3 -w 5 -I "$interface" "$router" && continue
        echo "network: router $router does not answer; asking DHCP for a new lease"
        if pid=$(cat "$run/udhcpc.pid" 2>/dev/null); then
          kill "$pid" 2>/dev/null
          for _ in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$pid" 2>/dev/null || break; sleep 1; done
        fi
        rm -f "$run/router"
        lease "$event" || echo "network: udhcpc failed"
      done
    ) &
    ;;
  event)
    case "${3:?stage}" in
      deconfig)
        ip addr flush dev "$interface"
        ip link set "$interface" up
        ;;
      bound | renew)
        changed=
        # A renewal keeps the address: flushing it would drop the route and
        # interrupt open connections every half lease.
        if ! ip -4 addr show dev "$interface" | grep -q "inet $ip/$mask "; then
          ip addr flush dev "$interface"
          ip addr add "$ip/$mask" dev "$interface"
          changed=1
        fi
        gateway=
        for r in ${router:-}; do gateway=$r; break; done
        if [ -n "$gateway" ]; then
          ip route replace default via "$gateway" dev "$interface"
          [ "$(cat "$run/router" 2>/dev/null)" = "$gateway" ] || changed=1
          echo "$gateway" > "$run/router"
        else
          rm -f "$run/router"
        fi
        text=
        for d in ${dns:-}; do text="${text}nameserver $d
"; done
        if [ ! -e "$run/resolv.conf" ] ||
          [ "$(cat "$run/resolv.conf")" != "$(printf '%s' "$text")" ]; then
          printf '%s' "$text" > "$run/resolv.conf"
          changed=1
        fi
        if [ -n "$changed" ]; then
          echo "network: $ip/$mask via ${gateway:-no router}, dns ${dns:-none in the lease}"
        fi
        ;;
    esac
    ;;
  *)
    echo "network.sh: unknown action $action" >&2
    exit 2
    ;;
esac
