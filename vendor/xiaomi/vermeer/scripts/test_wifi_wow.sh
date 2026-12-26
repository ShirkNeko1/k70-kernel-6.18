#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Exercise the board policy, runtime wake and PCIe link recovery without a radio.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
bin=$(mktemp)
trap 'rm -f -- "$bin"' EXIT
{
cat <<'C'
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <linux/if_ether.h>
#include <endian.h>
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#if __BYTE_ORDER == __LITTLE_ENDIAN
#define htons(x) __builtin_bswap16(x)
#else
#define htons(x) (x)
#endif
#define ether_addr_copy(d, s) memcpy(d, s, ETH_ALEN)
struct channel { int band; };
struct cfg80211_chan_def { struct channel *chan; int width; };
struct ieee80211_vif {
        struct { bool assoc; u8 ap_addr[6]; } cfg;
        struct { struct { struct cfg80211_chan_def oper; } chanreq; } bss_conf;
        bool p2p, mld;
        u8 addr[6];
        int type, offload_flags;
};
#define ieee80211_vif_is_mld(vif) ((vif)->mld)
#define NL80211_BAND_5GHZ 1
#define NL80211_CHAN_WIDTH_160 160
#define HZ 100
static unsigned long jiffies = 10;
#define CONFIG_XIAOMI_VERMEER
#define wiphy_dev(wiphy) (&radio)
#define ether_addr_equal(a, b) (!memcmp(a, b, ETH_ALEN))
#define min_t(t, a, b) ((a) < (b) ? (a) : (b))
#define time_before(a, b) ((long)((a) - (b)) < 0)
struct device { bool matched, wake; int hold; bool pci, direct_disabled; int requests; struct { int runtime_status; bool wakeirq; } power; };
#define NL80211_IFTYPE_STATION 2
#define IEEE80211_OFFLOAD_ENCAP_ENABLED 1
#define vermeer_wifi_is_wcn7850(dev) ((dev)->matched)
#define device_may_wakeup(dev) ((dev)->wake)
#define pm_wakeup_event(dev, ms) ((dev)->hold = (ms))
#define EXPORT_SYMBOL_GPL(name)
struct cfg80211_wowlan { bool magic_pkt, nd_config; int n_patterns; };
struct cfg80211_pkt_pattern { const u8 *mask, *pattern; int pattern_len, pkt_offset; };
C
sed -n '/^static bool vermeer_wifi_station(/,/^EXPORT_SYMBOL_GPL(vermeer_wifi_assoc_wake)/p' drivers/platform/xiaomi/vermeer/wifi.c
sed -n '/^struct vermeer_wifi_retry {/,/^};/p' include/linux/vermeer_wifi.h
sed -n '/^void vermeer_wifi_handshake_timeout(/,/^}/p' drivers/platform/xiaomi/vermeer/wifi.c
cat <<'C'
static struct device radio = { .matched = true };
C
sed -n '/^bool vermeer_wifi_keep_pno(/,/^}/p' drivers/platform/xiaomi/vermeer/wifi.c
sed -n '/^int vermeer_wifi_sta_patterns(/,/^}/p' drivers/platform/xiaomi/vermeer/wifi.c
cat <<'C'
#define IS_ENABLED(x) 1
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
typedef int irqreturn_t;
enum rpm_status { RPM_ACTIVE, RPM_RESUMING, RPM_SUSPENDING, RPM_SUSPENDED };
#define IRQ_HANDLED 1
#define dev_pm_test_driver_flags(dev, flag) ((dev)->direct_disabled)
#define pm_request_resume(dev) ((dev)->requests++)
#define dev_info_ratelimited(...)
C
sed -n '/^static irqreturn_t vermeer_wifi_wake(/,/^}/p' drivers/platform/xiaomi/vermeer/wifi.c
cat <<'C'
static void test_wake(void)
{
        for (int i = 0; i < 16; i++) {
                struct device d = { .direct_disabled = i & 4, .wake = i & 8 };
                d.power.runtime_status = i & 3;
                assert(vermeer_wifi_wake(96, &d) == IRQ_HANDLED);
                assert(d.requests == ((i & 4) && (i & 2)));
                assert(d.hold == ((i & 8) ? 1000 : 0));
        }
}

static void test_handshake_retry(void)
{
        struct channel channel = { NL80211_BAND_5GHZ };
        struct ieee80211_vif vif = { .type = NL80211_IFTYPE_STATION,
                .cfg.ap_addr = {2,1,2,3,4,5} };
        struct vermeer_wifi_retry retry = {};
        vif.bss_conf.chanreq.oper.chan = &channel;
        vif.bss_conf.chanreq.oper.width = 80;
        vermeer_wifi_handshake_timeout(&radio, &vif, &retry);
        assert(!retry.expires);
        vif.bss_conf.chanreq.oper.width = 160;
        vermeer_wifi_handshake_timeout(&radio, &vif, &retry);
        assert(retry.expires == jiffies + 120 * HZ);
        assert(ether_addr_equal(retry.bssid, vif.cfg.ap_addr));
}

static bool matches(struct cfg80211_pkt_pattern *p, struct ethhdr *packet)
{
        assert(p->pattern_len == ETH_HLEN && !p->pkt_offset);
        for (int i = 0; i < ETH_HLEN; i++)
                if ((p->mask[i / 8] & (1 << (i % 8))) &&
                    p->pattern[i] != ((u8 *)packet)[i])
                        return false;
        return true;
}

#include <stddef.h>
#include <errno.h>
#define container_of(p, t, field) ((t *)((char *)(p) - offsetof(t, field)))
#define cmpxchg(p, o, n) __sync_val_compare_and_swap(p, o, n)
enum { NOTIFY_DONE, NOTIFY_OK, NETEVENT_NEIGH_UPDATE, AF_INET, AF_INET6, NTF_ROUTER = 128,
       NUD_FAILED = 32 };
typedef unsigned long long u64;
#define __aligned(n) __attribute__((aligned(n)))
#define xchg(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define neigh_ha_snapshot(dst, n, dev) ether_addr_copy(dst, (n)->ha)
#define is_valid_ether_addr(a) (ether_addr_to_u64(a) && !((a)[0] & 1))
static u64 ether_addr_to_u64(const u8 *a)
{
        u64 v = 0;
        memcpy(&v, a, ETH_ALEN);
        return v;
}
struct wiphy { int queued, flags; };
struct wiphy_work { int pending; };
struct wiphy_delayed_work { struct wiphy_work work; unsigned int delay; };
#define wiphy_delayed_work_pending(w, d) ((d)->delay != 0)
#define wiphy_delayed_work_queue(w, d, t) ((d)->delay = (t))
#define wiphy_delayed_work_cancel(w, d) do { assert(!registered); (d)->delay = 0; } while (0)
struct wireless_dev { struct wiphy *wiphy; };
struct net_device { struct wireless_dev *ieee80211_ptr; int addr_len; };
struct neigh_table { int family; };
struct neighbour {
        struct net_device *dev;
        struct neigh_table *tbl;
        int flags, nud_state, dead;
        u8 ha[ETH_ALEN];
};
struct notifier_block { int (*notifier_call)(struct notifier_block *, unsigned long, void *); };
static int registration, registered;
#define netdev_info(...) ((void)0)
#define lockdep_assert_wiphy(w) ((void)0)
#define register_netevent_notifier(nb) (registered = !registration, registration)
#define unregister_netevent_notifier(nb) (registered = 0)
#define wiphy_work_queue(w, work) ((w)->queued++, (work)->pending = 1)
#define wiphy_work_cancel(w, work) do { assert(!registered); (work)->pending = 0; } while (0)
C
sed -n '/^struct vermeer_wifi_monitor {/,/^};/p' include/linux/vermeer_wifi.h
sed -n '/^static bool vermeer_wifi_router_failed/,/^EXPORT_SYMBOL_GPL(vermeer_wifi_monitor_stop/p' \
    drivers/platform/xiaomi/vermeer/wifi.c
cat <<'C'
static void test_router_monitor(void)
{
        struct wiphy w = {};
        struct wireless_dev wd = { &w };
        struct net_device dev = { &wd, ETH_ALEN }, other = {};
        struct neigh_table tbl = { AF_INET6 };
        struct neighbour n = { &other, &tbl, NTF_ROUTER, NUD_FAILED, 0, {2,1,2,3,4,5} };
        struct wiphy_work work = {};
        struct wiphy_delayed_work restore = {};
        struct vermeer_wifi_monitor mon = {};

        registration = -1;
        vermeer_wifi_monitor_start(&mon, &dev, &work);
        assert(!mon.netdev && !registered);
        registration = 0;
        jiffies = ~0UL - HZ;
        vermeer_wifi_monitor_start(&mon, &dev, &work);
        assert(registered);
#define update() mon.nb.notifier_call(&mon.nb, NETEVENT_NEIGH_UPDATE, &n)
        assert(!mon.nb.notifier_call(&mon.nb, 0, NULL));
        assert(!update());
        n.dev = &dev;
        tbl.family = 0;
        assert(!update());
        tbl.family = AF_INET6;
        n.flags = 0;
        assert(!update());
        n.flags = NTF_ROUTER;
        n.nud_state = 0;
        assert(!update() && !w.queued);
        assert(mon.router_mac == ether_addr_to_u64(n.ha));
        assert(!vermeer_wifi_monitor_recover(&mon, &restore));
        assert(!restore.delay && !mon.awake);
        n.nud_state = NUD_FAILED;
        n.dead = 1;
        assert(!update());
        n.dead = 0;
        radio.wake = true;
        assert(update() && w.queued == 1 && radio.hold == 1000);
        assert(mon.pending && !mon.awake);
        assert(vermeer_wifi_monitor_recover(&mon, &restore));
        assert(mon.awake && restore.delay == 5 * HZ && radio.hold == 5000);
        assert(!vermeer_wifi_monitor_recover(&mon, &restore));
        mon.awake = false;
        restore.delay = 0;
        radio.wake = false;
        radio.hold = 0;
        tbl.family = AF_INET;
        n.flags = 0;
        jiffies += 60 * HZ - 1;
        assert(!update());
        jiffies++;
        n.ha[5]++;
        assert(!update());
        n.ha[5]--;
        assert(update() && w.queued == 2 && !radio.hold);
        assert(vermeer_wifi_monitor_recover(&mon, &restore) && !radio.hold);
        vermeer_wifi_monitor_stop(&mon, &restore);
        assert(!registered && !work.pending && !mon.netdev);
        assert(!restore.delay && !mon.awake && !mon.pending);
        vermeer_wifi_monitor_start(&mon, &dev, &work);
        assert(!update());
        tbl.family = AF_INET6;
        n.flags = NTF_ROUTER;
        assert(update());
        vermeer_wifi_monitor_stop(&mon, &restore);
        assert(!mon.pending && !work.pending);
#undef update
}

#define CONFIG_PCI 1
#define CONFIG_PM_SLEEP 1
#define PM_SUSPEND_TO_IDLE 1
static int pm_suspend_target_state;
struct pci_dev { int domain, current_state; bool present; };
static struct pci_dev endpoint;
#define PCI_D0 0
#define dev_is_pci(dev) ((dev)->pci)
#define to_pci_dev(dev) (&endpoint)
#define pci_domain_nr(bus) endpoint.domain
#define pci_device_is_present(p) ((p)->present)
static int saves, save_ret;
#define pci_save_state(p) (saves++,save_ret)
#define dev_info_once(...) ((void)0)
C
sed -n '/^int vermeer_wifi_save_pci_state(/,/^}/p' drivers/platform/xiaomi/vermeer/wifi.c
cat <<'C'
static void test_retained_wow(void)
{
        for (int i = 0; i < 256; i++) {
                struct device dev = { .matched = i & 1, .wake = i & 2, .pci = i & 4,
                                      .power.wakeirq = i & 8 };
                pm_suspend_target_state = !!(i & 16);
                endpoint.domain = !(i & 32);
                endpoint.current_state = !(i & 64);
                endpoint.present = i & 128;
                saves = 0;
                save_ret = -EIO;
                assert(vermeer_wifi_save_pci_state(&dev) ==
                       (i == 255 ? -EIO : i == 127 ? -ENOLINK : 0));
                assert(saves == (i == 255));
                if (i == 255) {
                        save_ret = 0;
                        assert(!vermeer_wifi_save_pci_state(&dev) && saves == 2);
                }
        }
}

#define __iomem
#define U16_MAX 0xffff
#define U32_MAX 0xffffffff
#define PCI_EXP_LNKSTA_DLLLA 0x2000
#define PCI_EXP_LNKSTA_LT 0x800
#define PARF_LTSSM 0x1b0
#define LTSSM_EN 0x100
#define guard(type) (void)
static int drv_lock;
#define dev_warn_ratelimited(...)
#define dev_err_ratelimited(...)
#define usleep_range(a,b) ((void)0)
static bool fault;
static u16 link_status, after;
static volatile u32 control;
static int writes, polls;
#define readw(reg) link_status
#define readl(reg) control
#define writel(v,reg) do { control = (v); writes++; } while (0)
#define readw_poll_timeout(addr,val,cond,delay,timeout) ({ \
        assert((timeout) == (polls ? 100000 : 20000)); \
        (val) = polls++ ? after : link_status; (cond) ? 0 : -ETIMEDOUT; })
C
sed -n '/^static bool vermeer_link_ready(/,/^}/p; /^int vermeer_pcie_check_link(/,/^}/p' drivers/platform/xiaomi/vermeer/pcie-qcom-vermeer.c
cat <<'C'
static void test_link(void)
{
        const u16 training = PCI_EXP_LNKSTA_DLLLA | PCI_EXP_LNKSTA_LT;
        for (int i = 0; i < 9; i++) {
                fault = false;
                polls = writes = 0;
                control = i == 6 ? U32_MAX : 0x514;
                link_status = i == 0 ? PCI_EXP_LNKSTA_DLLLA : i == 1 ? U16_MAX :
                              i == 2 || i == 3 ? PCI_EXP_LNKSTA_LT : 0;
                after = i == 2 || i == 4 ? PCI_EXP_LNKSTA_DLLLA : 0;
                if (i >= 7) {
                        link_status = training;
                        after = i == 7 ? PCI_EXP_LNKSTA_DLLLA : training;
                }
                int ret = vermeer_pcie_check_link(NULL, NULL, NULL);
                assert(ret == (i == 1 || i == 6 ? -ENODEV :
                               i == 3 || i == 5 || i == 8 ? -ETIMEDOUT : 0));
                assert(fault == (i != 0));
                assert(writes == (i == 4 || i == 5 ? 2 : 0));
                assert(control == (i == 6 ? U32_MAX : 0x514));
        }
}

int main(void)
{
        struct ieee80211_vif vif = { .cfg.assoc = true, .addr = {2,1,2,3,4,5} };
        struct cfg80211_wowlan wow = { .magic_pkt = true };
        struct cfg80211_pkt_pattern p[2];
        struct ethhdr frames[2] = {}, packet = { .h_source = {2,9,8,7,6,5} };
        test_wake();
        test_handshake_retry();
        test_router_monitor();
        test_retained_wow();
        test_link();
        assert(vermeer_wifi_sta_patterns(&vif, &wow, p, frames, 1) == 0);
#define filters() vermeer_wifi_sta_patterns(&vif, &wow, p, frames, 2)
        assert(filters() == 2);
        for (int i = 0; i < 2; i++) {
                memcpy(packet.h_dest, vif.addr, ETH_ALEN);
                packet.h_proto = htons(i ? ETH_P_IPV6 : ETH_P_IP);
                assert(matches(&p[i], &packet) && !matches(&p[!i], &packet));
                packet.h_dest[5]++;
                assert(!matches(&p[i], &packet));
                memset(packet.h_dest, 0xff, ETH_ALEN);
                assert(!matches(&p[i], &packet));
                packet.h_dest[0] = 0x33;
                assert(!matches(&p[i], &packet));
                memcpy(packet.h_dest, vif.addr, ETH_ALEN);
                packet.h_proto = htons(ETH_P_ARP);
                assert(!matches(&p[i], &packet));
        }
        wow.n_patterns = 1;
        assert(!filters());
        wow.n_patterns = 0;
        wow.magic_pkt = false;
        assert(!filters());
        wow.magic_pkt = true;
        vif.p2p = true;
        assert(!filters());
        vif.p2p = false;
        vif.cfg.assoc = false;
        assert(!filters());

        for (int i = 0; i < 16; i++) {
                struct device dev = { .matched = i & 1, .wake = i & 2 };
                wow.magic_pkt = i & 4;
                wow.nd_config = i & 8;
                assert(vermeer_wifi_keep_pno(&dev, &wow) == (i == 7));
                vif.type = (i & 4) ? NL80211_IFTYPE_STATION : 3;
                vif.p2p = i & 8;
                vif.offload_flags = 3;
                vermeer_wifi_sta_tx(&dev, &vif);
                vermeer_wifi_assoc_wake(&dev, &vif);
                assert(vif.offload_flags == ((i == 5 || i == 7) ? 2 : 3));
                assert(dev.hold == (i == 7 ? 4500 : 0));
        }
}
C
} | "${HOSTCC:-cc}" -Wall -Werror -x c - -o "$bin"
"$bin"
echo 'Vermeer WoWLAN and PCIe tests passed'
