#!/usr/bin/env bash
set -Eeuo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="$(realpath -m -- "${LAB_BUILD:-$root/build}")"
state="$(realpath -m -- "${LAB_STATE:-$build/lab-state}")"
prefix="${LAB_PREFIX:-gnss5g}"
roles=(access switch router upf server)
[[ $prefix =~ ^[a-zA-Z0-9_-]{1,32}$ ]] || { echo "Invalid LAB_PREFIX" >&2; exit 2; }

ns() { ip netns exec "$prefix-$1" "${@:2}"; }
link() { ip -n "$prefix-$1" link "${@:2}"; }
address() { ip -n "$prefix-$1" addr "${@:2}"; }
route() { ip -n "$prefix-$1" route "${@:2}"; }

pair() {
    link "$1" add "$2" type veth peer name "$4" netns "$prefix-$3"
    link "$1" set "$2" up
    link "$3" set "$4" up
}

debug_flag() {
    if [[ -f $state/debug ]]; then
        cat -- "$state/debug"
    else
        printf '%s\n' "${LAB_DEBUG:-0}"
    fi
}

start() {
    local role=$1 name=$2
    shift 2
    (trap - ERR; exec ip netns exec "$prefix-$role" env LAB_DEBUG="$(debug_flag)" "$@") >> "$state/$name.log" 2>&1 &
    local pid=$!
    echo "$pid" > "$state/$name.pid"
    sleep 0.15
    if ! kill -0 "$pid" 2>/dev/null; then
        cat "$state/$name.log" >&2
        return 1
    fi
}

stop() {
    local role=$1 name=$2 pid
    [[ -f $state/$name.pid ]] || return 0
    read -r pid < "$state/$name.pid"
    if ip netns identify "$pid" 2>/dev/null | grep -Fxq "$prefix-$role"; then
        kill -TERM "$pid" 2>/dev/null || true
        for _ in {1..20}; do
            kill -0 "$pid" 2>/dev/null || break
            sleep 0.05
        done
        if ip netns identify "$pid" 2>/dev/null | grep -Fxq "$prefix-$role"; then
            kill -KILL "$pid" 2>/dev/null || true
        fi
    fi
    rm -f -- "$state/$name.pid"
}

teardown() {
    [[ -f $state/owner ]] && [[ $(cat "$state/owner") == "$prefix" ]] || return 0
    local role pid
    stop server sftp
    stop access gnb
    stop upf upf
    stop server rtcm
    stop server health
    stop switch switch
    stop router router
    for role in "${roles[@]}"; do
        while read -r pid; do
            [[ -n $pid ]] && kill -KILL "$pid" 2>/dev/null || true
        done < <(ip netns pids "$prefix-$role" 2>/dev/null || true)
        ip netns del "$prefix-$role" 2>/dev/null || true
    done
    rm -f -- "$state"/owner "$state"/mode "$state"/vlan "$state"/profile "$state"/debug "$state"/*.pid
}

write_gnb_config() {
    local candidate
    candidate=$(mktemp "$state/gnb.conf.XXXXXX")
    cat > "$candidate" <<CONFIG
listen 192.0.2.2:2152
session tun-rover 198.51.100.2:2152 1001 $1 10.23.0.2 gnb
session tun-rover2 198.51.100.2:2152 2001 2002 10.23.0.3 gnb
CONFIG
    mv -fT -- "$candidate" "$state/gnb.conf"
}

start_tunnels() {
    if [[ $profile == dual ]]; then
        write_gnb_config 1002
        cat > "$state/upf.conf" <<'CONFIG'
listen 198.51.100.2:2152
session tun-upf 192.0.2.2:2152 1002 1001 10.23.0.2 upf
session tun-upf2 192.0.2.2:2152 2002 2001 10.23.0.3 upf
CONFIG
        start access gnb "$build/gtp_tunnel" --config "$state/gnb.conf"
        start upf upf "$build/gtp_tunnel" --config "$state/upf.conf"
    else
        start_gnb 1002
        start upf upf "$build/gtp_tunnel" tun-upf 198.51.100.2:2152 192.0.2.2:2152 1002 1001
    fi
}

start_gnb() {
    start access gnb "$build/gtp_tunnel" tun-rover 192.0.2.2:2152 198.51.100.2:2152 1001 "$1"
}

start_sftp() {
    local files="$state/sftp" staging public_key
    if [[ ! -e $files ]]; then
        staging=$(mktemp -d -- "$state/sftp.XXXXXX")
        if ! (
            umask 077
            mkdir -- "$staging/export" &&
                python3 "$root/scripts/fixture.py" "$staging/export/demo.rtcm3" &&
                openssl genpkey -algorithm ED25519 -out "$staging/host.pem" &&
                ssh-keygen -q -t ed25519 -N '' -f "$staging/rover_ed25519" &&
                public_key=$("$build/sftp_server" --host-public-key "$staging/host.pem") &&
                printf '[10.24.0.2]:2222 %s\n' "$public_key" > "$staging/known_hosts" &&
                mv -T -- "$staging" "$files"
        ); then
            rm -rf -- "$staging"
            echo "Failed to prepare SFTP keys and export under $state" >&2
            return 1
        fi
    fi
    start server sftp "$build/sftp_server" 10.24.0.2:2222 "$files/export" \
        "$files/host.pem" lab "$files/rover_ed25519.pub"
}

set_gnb_rx_teid() {
    if [[ $profile == single ]]; then
        stop access gnb
        start_gnb "$1"
        return
    fi
    local pid baseline
    read -r pid < "$state/gnb.pid"
    ip netns identify "$pid" | grep -Fxq "$prefix-access" || return 1
    baseline=$(grep -c '^gtp_tunnel_reloaded ' "$state/gnb.log" || true)
    write_gnb_config "$1"
    kill -HUP "$pid"
    for _ in {1..40}; do
        if [[ $(grep -c '^gtp_tunnel_reloaded ' "$state/gnb.log" || true) -gt $baseline ]]; then
            return
        fi
        sleep 0.05
    done
    echo "gNB did not acknowledge config reload. Check $state/gnb.log" >&2
    return 1
}

create_tun() {
    ns "$1" ip tuntap add dev "$2" mode tun
    link "$1" set "$2" mtu 1464 up
}

setup_dual_rover() {
    # The source selects its session when the probe binds to the second UE IP.
    ns access sysctl -qw net.ipv4.conf.all.rp_filter=0 net.ipv4.conf.default.rp_filter=0
    create_tun access tun-rover2
    create_tun upf tun-upf2
    address access add 10.23.0.3/32 dev tun-rover2
    route access add 10.24.0.0/24 dev tun-rover2 table 10200
    ip -n "$prefix-access" rule add priority 10200 from 10.23.0.3/32 lookup 10200
    route upf add 10.23.0.3/32 dev tun-upf2
    route server add 10.23.0.3/32 via 10.24.0.1
}

start_switch() {
    start switch switch "$build/l2_switch" "access0:access:$1" "trunk0:trunk:100"
}

configure_vlan() {
    local current
    current=$(cat "$state/vlan")
    [[ $current != "$1" ]] || return 0
    if [[ $mode == cpp ]]; then
        stop switch switch
        start_switch "$1"
    else
        ns switch bridge vlan del dev access0 vid "$current"
        ns switch bridge vlan add dev access0 vid "$1" pvid untagged
    fi
    echo "$1" > "$state/vlan"
    ip -n "$prefix-access" neigh flush dev n3 || true
}

setup() {
    local mode=$1 profile=$2 debug=${LAB_DEBUG:-0} role binary dependency
    [[ $mode == linux || $mode == cpp ]] || { echo "Mode must be linux or cpp" >&2; return 2; }
    [[ $profile == single || $profile == dual ]] || { echo "Profile must be single or dual" >&2; return 2; }
    [[ $debug == 0 || $debug == 1 ]] || { echo "LAB_DEBUG must be 0 or 1" >&2; return 2; }
    [[ $EUID == 0 ]] || { echo "Run setup with sudo on an Ubuntu host with network namespace support" >&2; return 1; }
    [[ -c /dev/net/tun ]] || { echo "Missing /dev/net/tun" >&2; return 1; }
    for binary in gtp_tunnel rtcm_server rover_client sftp_server; do
        [[ -x $build/$binary ]] || { echo "Build $binary first ($build)" >&2; return 1; }
    done
    for dependency in openssl ssh-keygen; do
        command -v "$dependency" >/dev/null || { echo "Install $dependency for SFTP" >&2; return 1; }
    done
    if [[ $mode == cpp ]]; then
        command -v ethtool >/dev/null || { echo "Install ethtool for cpp mode" >&2; return 1; }
        [[ -x $build/l2_switch && -x $build/ipv4_router ]] || { echo "Build l2_switch and ipv4_router first ($build)" >&2; return 1; }
    fi
    mkdir -p -- "$state"
    [[ ! -e $state/owner ]] || { echo "Lab state exists. Run down first." >&2; return 1; }
    for role in "${roles[@]}"; do
        if [[ -e /run/netns/$prefix-$role ]]; then
            echo "Namespace $prefix-$role already exists" >&2
            return 1
        fi
    done
    echo "$prefix" > "$state/owner"
    trap teardown ERR
    printf '%s\n' "$debug" > "$state/debug"
    for role in "${roles[@]}"; do
        ip netns add "$prefix-$role"
        link "$role" set lo up
        ns "$role" sysctl -qw net.ipv6.conf.all.disable_ipv6=1
        ns "$role" sysctl -qw net.ipv6.conf.default.disable_ipv6=1
    done

    pair access n3 switch access0
    pair switch trunk0 router trunk0
    pair router n3right upf n3
    pair upf dn server eth0
    link router add link trunk0 name vlan100 type vlan id 100
    link router set vlan100 up
    address access add 192.0.2.2/24 dev n3
    address upf add 198.51.100.2/24 dev n3
    address upf add 10.24.0.1/24 dev dn
    address server add 10.24.0.2/24 dev eth0
    route access add 198.51.100.2/32 via 192.0.2.1
    route upf add 192.0.2.2/32 via 198.51.100.1
    route server add 10.23.0.2/32 via 10.24.0.1
    ns upf sysctl -qw net.ipv4.ip_forward=1

    if [[ $mode == cpp ]]; then
        ns router sysctl -qw net.ipv4.ip_forward=0
        ns access ethtool -K n3 tx off
        ns upf ethtool -K n3 tx off
        start_switch 100
        start router router "$build/ipv4_router" vlan100:192.0.2.1/24 n3right:198.51.100.1/24
    else
        link switch add bridge0 type bridge vlan_filtering 1 vlan_default_pvid 0
        link switch set access0 master bridge0
        link switch set trunk0 master bridge0
        ns switch bridge vlan add dev access0 vid 100 pvid untagged
        ns switch bridge vlan add dev trunk0 vid 100
        link switch set bridge0 up
        address router add 192.0.2.1/24 dev vlan100
        address router add 198.51.100.1/24 dev n3right
        ns router sysctl -qw net.ipv4.ip_forward=1
    fi

    create_tun access tun-rover
    create_tun upf tun-upf
    address access add 10.23.0.2/32 dev tun-rover
    route access add 10.24.0.0/24 dev tun-rover src 10.23.0.2
    route upf add 10.23.0.2/32 dev tun-upf
    if [[ $profile == dual ]]; then
        setup_dual_rover
    fi
    : > "$state/gnb.log"
    : > "$state/upf.log"
    start_tunnels

    if [[ -z ${LAB_RTCM_FILE:-} ]]; then
        python3 "$root/scripts/fixture.py" "$state/demo.rtcm3"
    fi
    start server rtcm "$build/rtcm_server" 10.24.0.2:9000 "${LAB_RTCM_FILE:-$state/demo.rtcm3}" 250
    start server health python3 "$root/scripts/health.py"
    start_sftp
    echo 100 > "$state/vlan"
    echo "$mode" > "$state/mode"
    echo "$profile" > "$state/profile"
    trap - ERR
    echo "$prefix is up ($mode/$profile). Logs: $state"
}

usage() {
    echo "Usage: $0 up [linux|cpp] [single|dual] | down | exec {access|switch|router|upf|server} COMMAND... | fault {clear|teid|vlan}" >&2
    exit 2
}

[[ $# -ge 1 ]] || usage
case "$1" in
    up)
        [[ $# -le 3 ]] || usage
        setup "${2:-linux}" "${3:-single}"
        ;;
    down)
        [[ $# == 1 ]] || usage
        teardown
        ;;
    exec)
        [[ $# -ge 3 ]] || usage
        case "$2" in
            access|switch|router|upf|server)
                ip netns exec "$prefix-$2" env LAB_DEBUG="$(debug_flag)" "${@:3}"
                ;;
            *) usage ;;
        esac
        ;;
    fault)
        [[ $# == 2 && -f $state/mode && -f $state/owner ]] || usage
        [[ $(cat "$state/owner") == "$prefix" ]] || usage
        mode=$(cat "$state/mode")
        profile=$(cat "$state/profile" 2>/dev/null || echo single)
        case "$2" in
            teid) set_gnb_rx_teid 1999 ;;
            vlan) configure_vlan 200 ;;
            clear)
                configure_vlan 100
                set_gnb_rx_teid 1002
                ;;
            *) usage ;;
        esac
        ;;
    *) usage ;;
esac
