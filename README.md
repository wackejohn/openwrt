# OpenWrt Personal Build (`wacke` 分支)

基于 OpenWrt 官方 `main`（Linux 6.18）与 `JuliusBairaktaris/openwrt-nss-edma` (`ppe-nss`) 深度定制的个人路由器固件源码树。

配套定制 Feeds（已在 `feeds.conf.default` 中默认指向 `wacke` 分支）：
- **packages**: https://github.com/wackejohn/packages/tree/wacke
- **luci**: https://github.com/wackejohn/luci/tree/wacke

---

## 核心内核 Hack 与网络特性

### 1. WireGuard 流量混淆 + TCP 传输 + 入向 IP 记忆
- **内核补丁**：`target/linux/generic/hack-6.18/999-wireguard-with-obf-save-incommig-ip-tcp-6.18_v6.patch`
- 支持 WireGuard 协议混淆（obfuscation）、TCP 传输封装及多出口场景下的入向 IP 源地址记忆，配套 LuCI `luci-proto-wireguard` 界面直接配置。

### 2. Qualcomm PPE / NSS-EDMA 硬件卸载与 Wi-Fi 加速
- 集成 `openwrt-nss-edma` (`ppe-nss`) 分支：
  - `qca_ppe` / `qca_edma` 硬件流表卸载、DCB 与 QCA 802.1Q / 802.1ad DSA Tag 硬件转发卸载；
  - `ath11k` + `nss-wifi-drv` Wi-Fi NSS 固件卸载（含 QCN9074、160MHz、桥接 VLAN 卸载及异常恢复）；
  - 内置 `ppe-help` 卸载诊断工具与 `ramoops` pstore 崩溃日志取证。

### 3. 其他内核补丁
- `650-netfilter-add-xt_FLOWOFFLOAD-target.patch`：Netfilter Flow Offload 支持；
- `710-net-sched-sch_cake-configure-sync_time-via-debugfs.patch`：CAKE QoS `sync_time` debugfs 可调；
- `941-enable_mlc_ubifs.patch`：MLC NAND UBIFS 支持；
- `262-lib-crypto-unhide.patch`：Linux 6.18 加密库符号暴露。

---

## 核心软件栈定制（配套 `packages:wacke` & `luci:wacke`）

### 1. 新版 nftables `mwan3` 多线负载均衡 + 原生双栈 + 无 NAT66
- **原生双栈配置（`option family 'both'`）**：通过 `/lib/mwan3/mwan3-expand-dualstack.uc` 运行时展开，`/etc/config/mwan3` 中每条双栈 WAN 仅需 1 份 `interface` / `member` / `policy`，底层保留 IPv4/IPv6 独立健康探测与故障切换，配套 LuCI 双栈合并管理视图。
- **无 NAT66 多 WAN IPv6（`ipv6_routing='on'`）**：本口原生 PD 前缀流量零 NAT 直出，跨口分流与故障切换自动执行 1:1 无状态前缀映射（NPTv6 `snat/dnat prefix-map`），掉线自动弃用旧前缀。
- **运营商 nftset 与 GFWList 自动更新**：`mwan3-list-update.uc` + LuCI 规则列表更新页（默认 EdgeOne CN 镜像，支持 Telegram v4/v6 拆分、cron 定时与日志查看）。

### 2. 多运营商智能 Unbound DNS 联动
- Unbound 定制补丁：支持按端口隔离转发与缓存（`:6053` 默认、`:6054` `gfw.`、`:6055` `cu.`、`:6056` `cm.`）、按端口/域名/nftset 精细 `filter-aaaa`（`has-a` / `always` / `off`）。
- `mwan3-dns-sync.uc` 自动联动：实时感知各运营商 WAN 状态，动态同步 Unbound 上游转发与 `mwan3_isp_dns` 精确出口路由（主用公共 DNS 自动钉选当前在线最高优先级运营商）。

### 3. ModemManager 短信管理器 + 本地持久化归档
- 集成并增强 `luci-app-sms-manager`（基于 `mmcli`）：支持收发/删除短信、USSD、AT 指令；
- 新增 `/etc/init.d/sms_archive` 后台 `procd` 守护进程与 **本地短信归档** LuCI 页面：自动将短信按 **收件箱**（`/etc/sms_archive/inbox.json`）与 **已发送**（`/etc/sms_archive/sent.json`）持久化保存到路由器本地，确认落盘后自动清理 Modem 存储，支持搜索与 JSON/CSV 导出。

### 4. 自有扩展软件包（已拆分整合至 `packages:wacke` & `luci:wacke`）
- 含 `mosdns 5.3.4` + `luci-app-mosdns`、`luci-app-passwall2 26.11.23-1`、`luci-theme-argon 3.2.0`、`OpenAppFilter v7.0.2`、`hysteria 2.14.0`、`chinadns-ng 2025.08.09`、`v2ray-plugin 5.57.0`、`xray-plugin 1.8.24`、`xt_wgobfs 0.6.2`、`luci-app-partexp`、`luci-app-tailscale`、`default-settings` 等。

---

## 定制硬件支持列表

| 平台 (`target`) | 定制 / 适配设备 |
| :--- | :--- |
| **`qualcommbe` (IPQ95xx)** | Turris Omnia NG (`ipq9574-turris-omnia-ng`)、TP-Link Deco BE85 v1 (`ipq9574-deco-be85-v1`)、Archer BE550 v1 (`ipq9554-archer-be550-v1`)、Linksys LN6001、Qualcomm RDP433 / Kiwi DVK / SBE1V1K |
| **`qualcommax` (IPQ807x / IPQ60xx)** | TP-Link TL-ER2260T (含 1G / BBB 变体)、Redmi AX6 (1G128 / 1G256 / stock)、Xiaomi AX3600 / AX9000、ZTE MF269、Dynalink DL-WRX36、AW1000、360V6、MR7350 / MR7500、EAP102 等（带 NSS/PPE 硬件卸载） |
| **`mvebu` (Cortex-A9)** | Turris Omnia、RTNASv3 (`armada-370-rtnasv3` / `mvsw`) |
| **`lantiq` (Falcon GPON)** | Huawei MA5671A / Lantiq Falcon SFP GPON 光猫棒（含 16MB Flash、低内存优化与 GPON 协议栈） |
| **`rockchip` (ARMv8)** | RK3399 TVI3315A (`rk3399-tvi3315a`) |
| **`kirkwood`** | 奇智通 501M v2 (`kirkwood-qizhitong-501m-v2`) |
| **`ath79`** | Belkin F9K1115 v2 (`qca9558_belkin_f9x-v2`) |

---

## 快速编译

```bash
git clone -b wacke https://github.com/wackejohn/openwrt.git
cd openwrt
./scripts/feeds update -a
./scripts/feeds install -a
make menuconfig
make -j$(nproc)
```

## 同步官方上游

```bash
git fetch origin
git merge -X ours origin/main
git push wacke wacke
```
