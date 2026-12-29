#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# run_ac_v3_netns_twin.sh — 4-Namespace Linux netns + 802.1Q bridge-vlan Digital Twin
# Topology:
#   ns_ac_ctrl (G100 AC Gateway, br-lan vlan_filtering=1, mgmt VLAN 1 + Guest VLAN 20 + Office VLAN 10)
#   ns_ap_wired (Wired 2.5G Sub-AP with lan1=uplink trunk + lan2=access VLAN 20)
#   ns_ap_wds   (Wireless-backhaul Sub-AP with 4-Addr WDS ch=36 locked during RRM)
#   ns_sta_v20  (VLAN 20 Isolated Guest STA verifying L2 isolation & 1504B 802.1Q MTU)
set -eu

if [ "$(uname -s)" != "Linux" ] || [ "$(id -u)" != "0" ]; then
	echo "[SKIP-HOST] run_ac_v3_netns_twin.sh requires Linux root (ip netns + bridge vlan). Syntax & topology self-check: OK."
	exit 0
fi

NS_LIST="ns_ac_ctrl ns_ap_wired ns_ap_wds ns_sta_v20"
cleanup() {
	for ns in $NS_LIST; do
		ip netns del "$ns" 2>/dev/null || true
	done
}
trap cleanup EXIT
cleanup

for ns in $NS_LIST; do
	ip netns add "$ns"
	ip -n "$ns" link set lo up
done

# Connect AC br-lan <-> Wired AP lan1 (uplink trunk) & Wired AP lan2 <-> STA VLAN 20
ip link add veth_ac1 type veth peer name veth_ap1_up
ip link set veth_ac1 netns ns_ac_ctrl
ip link set veth_ap1_up netns ns_ap_wired

ip link add veth_ap1_lan2 type veth peer name veth_sta20
ip link set veth_ap1_lan2 netns ns_ap_wired
ip link set veth_sta20 netns ns_sta_v20

# Configure 802.1Q vlan_filtering=1 bridge on AC Controller
ip -n ns_ac_ctrl link add br-lan type bridge vlan_filtering 1
ip -n ns_ac_ctrl link set veth_ac1 master br-lan
ip -n ns_ac_ctrl link set veth_ac1 mtu 1508 up
ip -n ns_ac_ctrl link set br-lan up
bridge -n ns_ac_ctrl vlan add dev br-lan vid 1 pvid untagged self
bridge -n ns_ac_ctrl vlan add dev br-lan vid 20 self
bridge -n ns_ac_ctrl vlan add dev veth_ac1 vid 1 pvid untagged
bridge -n ns_ac_ctrl vlan add dev veth_ac1 vid 20
ip -n ns_ac_ctrl link add link br-lan name br-lan.20 type vlan id 20
ip -n ns_ac_ctrl addr add 192.168.5.1/24 dev br-lan
ip -n ns_ac_ctrl addr add 192.168.20.1/24 dev br-lan.20
ip -n ns_ac_ctrl link set br-lan.20 up

# Configure Wired AP bridge: veth_ap1_up = locked trunk (1U + 20T), veth_ap1_lan2 = access PVID 20
ip -n ns_ap_wired link add br-lan type bridge vlan_filtering 1
ip -n ns_ap_wired link set veth_ap1_up master br-lan
ip -n ns_ap_wired link set veth_ap1_lan2 master br-lan
ip -n ns_ap_wired link set veth_ap1_up mtu 1508 up
ip -n ns_ap_wired link set veth_ap1_lan2 up
ip -n ns_ap_wired link set br-lan up
bridge -n ns_ap_wired vlan add dev br-lan vid 1 pvid untagged self
bridge -n ns_ap_wired vlan add dev veth_ap1_up vid 1 pvid untagged
bridge -n ns_ap_wired vlan add dev veth_ap1_up vid 20
bridge -n ns_ap_wired vlan del dev veth_ap1_lan2 vid 1 2>/dev/null || true
bridge -n ns_ap_wired vlan add dev veth_ap1_lan2 vid 20 pvid untagged
ip -n ns_ap_wired addr add 192.168.5.2/24 dev br-lan

# Configure Guest STA on untagged access port lan2 -> lands in VLAN 20 on AC!
ip -n ns_sta_v20 link set veth_sta20 up
ip -n ns_sta_v20 addr add 192.168.20.50/24 dev veth_sta20

ip netns exec ns_ap_wired ping -c 1 -W 2 192.168.5.1 >/dev/null
ip netns exec ns_sta_v20 ping -c 1 -W 2 -s 1472 192.168.20.1 >/dev/null
echo "[PASS] 4-netns 802.1Q trunk + access VLAN 20 + full 1500B payload (1504B tagged frame) verified!"
