# 受控 Fork 与镜像台账（TDD §4.7）

本文件登记 `thirdparty` 域内镜像内容的来源、同步状态与改动摘要。

**结构（2026-10-14 用户拍板）**：第三方包内容**镜像进本仓库**（`QuartzWrt-ThirdParty` 仍是唯一"收集器"，
feed 仍只有 `quartz` / `thirdparty` 两条，锁定沿用 thirdparty 的 commit）；受控 fork 仓库保留为
**上游跟踪 + `quartz` 适配分支**的改动脉络（无适配需求的走"上游直取"，不建 fork）；
同步走 `scripts/sync-mirrors.sh`（整仓镜像、排除 `.git`；可按条目排除不需要的包目录）。

| 来源 | 类型 | 镜像路径 | 锁定 | 改动/排除摘要 | 上次同步 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| [FUjr/QModem](https://github.com/FUjr/QModem)（fork：[quartzwrt/QModem](https://github.com/quartzwrt/QModem)） | 受控 Fork | `qmodem/` | fork `quartz` @ `7b9d878a`（镜像已同步；合入上游 main `cf4185d`——RM520N voip USB 音频稳定化，纯 voipd 范围，quartz 适配零冲突） | `version.mk` 固定 `PKG_RELEASE`——feeds 对 `^SHA` 锁定走 `--depth 1` 浅克隆，上游基于 git commit-count 的自动 release 在该形态下恒为 1（实测 `git rev-list --count HEAD .` = 1）→ bump 后版本号不变、apk 无法升级；改为固定值，由发布流程手动 bump。**注**：`luci-app-qmodem-next` 上游自带硬编码 `PKG_RELEASE:=4`（非 git-count 派生、跨构建稳定），保持原样。**适配点 ②（2026-10-18，蜂窝轮）**：`get_at_cfg` 增**可选 `lang` 参数**（`zh`\|`en`）——App 按自身界面语言请求预置命令标签语言，避免"中文 App + 英文路由器 LuCI"时拿到英文命令名；缺省行为不变（仍取 `luci.main.lang`），对网页端透明。**适配点 ③（2026-11-22，MH5000-82M）**：上游 `fa923942` 已改为“include 只过滤 AT 接口、网络接口独立发现”，因此撤回早先给 `1.0/1.1` 的 workaround，port rule 恢复只含 `1.2` AT 口；同轮保留 `modem_util.sh` 的 `log2sys` `user.debug`。**上游同步（2026-11-22）**：合入 `FUjr/QModem` main `550ea99`（45 commits：modem_scan 重构、AT flock、SIP/uplink、M02K88/M16K43、SMS addressing 等）；`qmi_wwan_q` 链路 MTU 修复已保留在 fork。**已推送（2026-11-22）**：fork `quartz` @ `f298cf1`；镜像与 fork 同源。 | 2026-10-14（`9ffada2`，`quartz1`；编译验证：qmodem + luci-app-qmodem-next + 依赖闭包 17 个 apk 产出 ✅）；2026-10-19（`a2c34f1`，`quartz2`）；2026-11-22（`f298cf1`：合入上游 `550ea99`；端口规则回退 + `flock`/`lang`/日志级别保留）；2026-12-05（`7b9d878`：合入上游 `cf4185d` voip 三提交〔净效果=音频初始化稳定化〕；sh -n 全过）；2026-12-09（工作树：FM350-GL/MediaTek 适配——`fibocom_hex_to_dec` 纯数字按十进制〔修复 ARFCN 620640→6424128、PCI 900→2304〕、MTK `ss_sinr` 直读 dB、带宽 0.2MHz÷5、NR band 由 ARFCN 回退、`AT+EMMCHLCK` 锁小区〔PCI+ARFCN / 仅 ARFCN / 解除〕、`AT+GTACT=14,6,3,...`、`+COPS` UTF-16BE hex 运营商名解码（`fibocom_decode_cops_name`）、NR 锁频保留当前 RAT 偏好（14/16/17/20 不再硬编码 17）、`+GTSENRDTEMP` 毫度换算修复 <10°C 显示、**包 postinst 重启 `qmodem_init`/`qmodem_network`**〔升级替换运行中的 modem_dial.sh 会让拨号守护退出，NL68K 复现并修复〕；`test_core_cmds.sh` 覆盖；H29K 真机 UI 锁定/解除、LTE/NR、频段锁定/偏好保持、APN 闭环/推荐、boot hook 重启、SIM 槽位、IMEI；NL68K/FM150 回归）；2026-12-10（`be7e741`：FM350 空 APN 拨号时按 `AT+CIMI` 的 IMSI 自动推断 cmnet/3gnet/ctnet/cbnet，查不到保持原语义；`QMODEM_RELEASE` 2→3）；2026-12-11（`QMODEM_RELEASE` 3→4：FM350/MTK `base_info` 快路径——温度直读 `+GTSENRDTEMP`、跳过 `+MTSM`/`+GTLADC`/`+CBC` 三条死命令〔CME ERROR/超时〕，冷缓存 4.7s→0.7-1.2s，消除 Dashboard 每 10s 的 `base_info failed` 连锁超时）；2026-12-14（工作树：FM350 IPv6 兜底默认路由——模组仅响应 RS、RA Router Lifetime **65535s** 且无周期性 RA，`odhcp6c` 18.2h 后 RA 默认路由过期、地址/前缀仍在〔无限 lifetime〕→「接口有 IPv6 地址但不能上网」；`set_if` 为 Fibocom/MTK 自动维护 `qmodem_<if6>_defroute`〔`::/0` via `fe80::1`，metric 1024，低于 RA 的 384/512/640〕，`flush_if` 同步清理，`ipv6_gateway` 可覆盖；`QMODEM_RELEASE` 4→5；NL68K 真机验证待随包升级） |
| [timsaya/openwrt-bandix](https://github.com/timsaya/openwrt-bandix)（fork：[quartzwrt/openwrt-bandix](https://github.com/quartzwrt/openwrt-bandix)） | 受控 Fork | `net/bandix/` | fork `main` @ `e9173f102306a447764b65a2a621bccd524c8c00` | —（纯镜像；后续按需裁剪支持 arch / 二进制下载源） | 2026-10-14（`c95b03d`；编译验证：`bandix-0.12.11-r1.apk` ✅）；2026-12-05（上游 +5：**0.12.12** + 监听地址/GeoIP 目录可配 + init 回归测试；契约审核——`get_device_status` 响应形状未变，新增方法不进 bridge 白名单；单包编译 ✅ `bandix-0.12.12-r1` / `luci-app-bandix-0.12.12-r5`） |
| [timsaya/luci-app-bandix](https://github.com/timsaya/luci-app-bandix)（fork：[quartzwrt/luci-app-bandix](https://github.com/quartzwrt/luci-app-bandix)） | 受控 Fork | `net/luci-app-bandix/` | fork `main` @ `108369b8da05f01296a3ed0210a2ab60809712e5` | —（纯镜像；Quartz 主题/i18n/App 联动适配落地时开 `quartz` 分支） | 2026-10-14（`159a6de`；编译验证：`luci-app-bandix-0.12.12-r1.apk` ✅）；2026-12-05（上游 +7：GeoIP 管理、按 `w_freq` 显示 Wi-Fi 频段、设备管理/连接监控 UI；配套 core 0.12.12；单包编译 ✅） |
| [sbwml/luci-app-mosdns](https://github.com/sbwml/luci-app-mosdns)（fork：[quartzwrt/luci-app-mosdns](https://github.com/quartzwrt/luci-app-mosdns)） | 受控 Fork（**整套收录**：应用 + 核心 + geo2txt） | `net/mosdns-luci/` | fork `quartz` @ `8645378a`（tag 基线 `v5.3.4-r14-quartz4`；基线上游 sbwml `v5` @ `a8a6caf`） | **整套改名适配（与基座原版 mosdns 并存零冲突；坑位 #45）**：核心包 `mosdns`→**`mosdns-quartz`**（`PKG_SOURCE` 显式 `mosdns-$(PKG_VERSION).tar.gz`）、二进制 `/usr/bin/mosdns`→`mosdns-quartz`、init `/etc/init.d/mosdns`→`mosdns-quartz`、应用依赖 `+mosdns`→`+mosdns-quartz`；引用点 6 处同步（hotplug/ucitrack/acl.d×2/basic.js/rpcd ucode `mosdns version`）；uci 文件、`/etc/mosdns/`、`/var/etc/mosdns.json`、rpcd 对象名保持不变。详见 fork 内 `QUARTZ-FORK.md` | 2026-10-14（`quartz4`；**VM 验收 ✅**：`apk add luci-app-mosdns` 自动解析整套、服务 `mosdns-quartz 5.3.4-r14` 运行、5335 端口 DNS 查询实测解析、页面〔basic/statistics/update〕渲染、探针 `services.mosdns.running=true`）；2026-12-05（`8645378`：合入 sbwml `v5`——`mosdns.uc` mkdir 路径修复、`luci.mosdns` 日志 256KiB 限制、核心 `r15`、`geo2txt 1.0.1` + 核心补丁 227–231〔文件位置冲突已按改名目录归位〕；改名适配完好〔`mosdns-quartz version` 保留〕；单包编译 ✅ `mosdns-quartz-5.3.4-r15` / `luci-app-mosdns-1.7.15-r1` / `geo2txt-1.0.1-r1`） |
| [JiaY-shi/fancontrol](https://github.com/JiaY-shi/fancontrol) | 上游直取 | `utils/fancontrol/` | tag `v2.1.0` @ `bdd72939b50a483333a6928f37bddce31259c002` | —（纯镜像；**一仓两包**：`fancontrol/` 守护进程〔hwmon PWM 连续调速，`auto` 自动发现 CPU/SoC 热区与 `pwmfan` hwmon，规避 hwmon 序号漂移〕+ `luci-app-fancontrol/` 配置页）。**来源说明**：vendor FNet3399 成品镜像内同名两包出自同作者旧版线（`fancontrol` 1-r3 / `luci-app-fancontrol` 1.0-r1，维护者 JiaY-shi；LuCI 侧 menu/acl 与 rockjake 分支逐字节同源），本条目取作者 2.x 演进版；设备侧调速曲线走 Builder `devices/erya_fnet-3399/` 的 uci-defaults，**不改包本身**（无适配需求故不建 fork） | 2026-10-16（`bdd7293`，tag `v2.1.0`；编译验证见 Builder `devices/erya_fnet-3399/README.md`） |
| [gdy666/luci-app-lucky](https://github.com/gdy666/luci-app-lucky) | 上游直取 | `net/lucky/`、`net/luci-app-lucky/` | commit `69305fef127259892ba4603e98f730f0330e5caa`（core `2.27.2-r3`、app `3.0.0-r28`） | **core 为预编译二进制**（上游只发二进制）：`lucky_2.27.2_Linux_{arm64,x86_64}.tar.gz`，逐架构 SHA256 固定；仅承诺 x86_64/aarch64；安装上游 `LICENSE` 到 `/usr/share/licenses/lucky/`。app 增 `+luci-compat`（Lua 控制器/视图）与 `PKG_PO_VERSION`。 | 2026-10-21（单包编译 ✅：`lucky-2.27.2-r3.apk`、`luci-app-lucky-3.0.0-r28.apk`）；**2026-12-05 漂移评估：上游 +4 至 core v3.5.0（`b07f65c2`，2026-11-04）——core Makefile 改 `PKG_HASH:=skip`（放弃逐架构哈希，违反本仓锁定纪律）且 `luci-app-lucky` 菜单补丁断（001-menu.patch hunk FAILED）；暂缓同步、维持 2.27.2 锁定，升级归专项轮（须恢复逐架构真实哈希 + 重写菜单补丁）** |
| [kiddin9/op-packages](https://github.com/kiddin9/op-packages)（KWRT 源集合） | 上游直取 | `net/luci-app-ttl/` | op-packages commit `6a9f4a92f2849518ae08b57c7516639d294e5124`（`luci-app-ttl` `0.0.7-r6`） | 纯 LuCI 镜像；补 `PKG_PO_VERSION`（避免 i18n 包版本为 0）。 | 2026-10-21（单包编译 ✅） |
| [EasyTier/EasyTier](https://github.com/EasyTier/EasyTier) + [kiddin9/op-packages](https://github.com/kiddin9/op-packages) | 预编译二进制 + 上游直取 | `net/easytier/`、`net/luci-app-easytier/` | core `v2.7.0`（aarch64 `8abc5d850ad140cd071475a2dd2b4b135f7e0e8b7271897f01fc08a5c0a9c1b0`、x86_64 `442238912065537c280869089217303e3d2813e9c5d2a6b14deaf25667065aa2`）；app `2.7.0-r15` @ `6a9f4a9` | **backend 重写**为 `PKG_SOURCE` + `PKG_SOURCE_URL` + 逐架构 `PKG_HASH`（原 op-packages 用 `PKG_HASH:=skip` + `wget`，不满足本 feed 校验要求）；仅 x86_64/aarch64；`unzip -j` 取平铺二进制；安装 LGPL-3.0 文本。app 原样镜像（运行期在线更新走 GitHub release）。 | 2026-10-21（单包编译 ✅） |
| [XGHeaven/homebox](https://github.com/XGHeaven/homebox) | 上游直取（预编译二进制） | `net/homebox/` | tag `v0.2.0`（`d9c540e40cd6955620edddc12cca16ecd9bf4e32`）；二进制 amd64 `7ecaf4cf2dc613fef060642bc999acc8b3e8bb93570be83ded1b7f8831eb0184` / arm64 `a8682498ae848489dcc4a5483f4e3a657cf4cf0a25af49a38f6751283b1046e8` | 薄 Makefile 直取上游 release 的 `homebox-linux-{amd64,arm64}-musl.tar.gz`（逐架构 `PKG_HASH`，仅 x86_64/aarch64）；init 固定 `homebox serve --host 0.0.0.0 --port 3300`（端口与 `luci-app-homebox` 的状态接口/跳转按钮一致），uci 仅 `enabled`/`logger`。**⚠ 授权：上游仓库无任何 LICENSE/许可声明（All rights reserved）**——2026-11-27 用户明示接受「按原样再分发上游二进制」（`PKG_LICENSE:=Proprietary`）；上游补许可或 QuartzWrt 商业化须重审。来源与哈希随包投放 `/usr/share/licenses/homebox/README`。**另**：`sirpdboy/luci-app-netspeedtest`（同类 HomeBox 前端）2026-03 被 GitHub DMCA 下架、`sirpdboy/netspeedtest` 内 homebox 为二次转包（v1.0.1，非上游版本）——**不采用** | 2026-11-27（单包编译 ✅ `homebox-0.2.0-r1.apk`，aarch64） |
| [kiddin9/op-packages](https://github.com/kiddin9/op-packages)（`luci-app-homebox`；上游源头 [selfcan/luci-app-homebox](https://github.com/selfcan/luci-app-homebox)，MIT） | 上游直取 | `net/luci-app-homebox/` | op-packages `6a9f4a9`（`1.0.1-r4`；该目录自 `6a9f4a9` 至 2026-11-27 HEAD `eb0dcb9` 逐文件哈希一致） | 纯 LuCI 镜像 + 直接适配（op-packages 不入 `sync-mirrors.sh` 全量同步，同 `luci-app-ttl`/`luci-app-easytier`）：三层菜单归组（`LUCI_CATEGORY:=QuartzWrt` / `LUCI_SUBMENU_FORCED:=2. Advanced`）、版本号归一 `1.0.1-r4`（`PKG_PO_VERSION` 同步）、补 `+luci-compat`（Lua 控制器/视图）。随目录附上游 MIT 全文（`LICENSE`，Copyright (c) 2022 Siriling）。**不改功能逻辑**（启用开关 + 状态 + 跳转 3300） | 2026-11-27（单包编译 ✅ `luci-app-homebox-1.0.1-r4.apk` + `luci-i18n-homebox-zh-cn-1.0.1-r4.apk`） |

**同步操作**：

```sh
scripts/sync-mirrors.sh                # 全量同步（或指定名称，如 mosdns-luci）
git diff --stat                        # ① review
# ② 更新本表「上次同步」与锁定；③ 提交
```

> **菜单归组补丁（2026-11-21，WP-14）**：`patches/<条目>/*.patch` 是镜像后的本地适配
> （三层菜单 `CATEGORY:=QuartzWrt` + `SUBMENU:=1. Base / 2. Advanced / 3. Device-Specific`），
> 由 `sync-mirrors.sh` 在 rsync 之后自动应用；上游漂移导致补丁失败即**硬失败**，
> 先 review 再更新补丁，**不要直接改镜像目录**（会被下次同步覆盖）。
> `easytier` / `luci-app-easytier` / `luci-app-ttl` / `luci-app-homebox` 不在同步映射内（op-packages 按目录镜像），
> 其菜单归组等适配为直接修改。

> **op-packages（KWRT 源集合，~335 MB）不纳入 `sync-mirrors.sh` 的全量 clone**：新收录包按目录镜像（GitHub API / tarball），锁定沿用上表记录的 commit；`lucky`/`luci-app-lucky` 已加入脚本（小仓库，取 `main`，同步后回写锁定）。

**上游 → fork 镜像（main）与适配分支跟进**（仅受控 Fork 条目）：

```sh
git remote add upstream <上游 URL>        # 仅首次
git fetch upstream && git checkout main && git merge --ff-only upstream/main && git push origin main
git checkout quartz && git rebase main    # 或 merge；随后单包编译 + 验收复验
# 发布：打 vX.Y.Z-quartzN tag → 更新本表 → 跑 sync-mirrors.sh → bump thirdparty 锁定
```

**发布前检查单**：① 逐来源同步上游（fork 先镜像 main、再 rebase 适配分支）；② 单包编译；
③ `scripts/sync-mirrors.sh` + review diff；④ 更新本表；⑤ 提交 → bump thirdparty 锁定（Builder `config/feeds.conf.extra`）。
