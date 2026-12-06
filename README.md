# QuartzWrt-ThirdParty (`thirdparty` feed)

<p align="center">
  <strong>QuartzWrt 的社区插件策展层</strong><br>
  上游直取 · 受控 Fork · 版本锁定 · 运行时资源登记
</p>

<p align="center">
  <img src="https://img.shields.io/badge/license-GPL--2.0-6E6E73" alt="GPL-2.0">
  <img src="https://img.shields.io/badge/feed-thirdparty-3DDC84" alt="thirdparty feed">
</p>

本仓库是 QuartzWrt 的 `thirdparty` Feed：把社区里值得用的 OpenWrt / LuCI 插件收进来，做版本锁定、必要的适配与运行时资源登记，再随 QuartzWrt 的签名软件源发布。

它不承载 QuartzWrt 自有核心（主题、Dashboard、daemon、app-api 在 [QuartzWrt-Packages](https://github.com/quartzwrt/QuartzWrt-Packages)），也不承载第三方主题（在 [QuartzWrt-Themes](https://github.com/quartzwrt/QuartzWrt-Themes)）。

## 收录原则

1. **薄 Makefile**：每个包只放 Makefile（`PKG_SOURCE_URL` + 锁定版本 + 校验和），源码由构建系统下载；禁止 Git Submodule。
2. **严格锁定**：`PKG_SOURCE_VERSION` 必须指向具体 Tag / commit，严禁 `master`；首次编译后回填 `PKG_MIRROR_HASH`。
3. **同名包不重复收录**：基座 / `quartz` Feed 已提供且满足需求的一律直接 `DEPENDS`；确需自有版本时在本 Feed 重命名，不依赖 feeds 顺序兜底。
4. **准入评估**：新包先过 TDD §6 清单（架构模式、上游活跃度、版本锁定、依赖冲突、内核前提、App 联动、许可证、供应链审计、Fork 判定）。

## 当前收录

| 包 | 上游 | 方式 | 锁定 / 状态 |
| :--- | :--- | :--- | :--- |
| `bandix` + `luci-app-bandix` | [timsaya/openwrt-bandix](https://github.com/timsaya/openwrt-bandix) / [luci-app-bandix](https://github.com/timsaya/luci-app-bandix) | 受控 Fork + 镜像 | **0.12.12**；契约审核通过，单包编译通过 |
| `qmodem`（含 `luci-app-qmodem-next`） | [FUjr/QModem](https://github.com/FUjr/QModem) | 受控 Fork + 镜像 | fork `quartz` @ `7b9d878`；合入上游 voip 同步；AT `lang`、端口规则等适配保留 |
| `luci-app-mosdns` + `mosdns-quartz` + `geo2txt` | [sbwml/luci-app-mosdns](https://github.com/sbwml/luci-app-mosdns) | 受控 Fork（整套收录） | `v5` 基线；核心改名 `mosdns-quartz` 与基座并存；r15 编译通过 |
| `fancontrol` + `luci-app-fancontrol` | [JiaY-shi/fancontrol](https://github.com/JiaY-shi/fancontrol) | 上游直取 | `v2.1.0`；FNet3399 预装，调速曲线走 Builder 设备层 |
| `lucky` + `luci-app-lucky` | [gdy666/luci-app-lucky](https://github.com/gdy666/luci-app-lucky) | 上游直取 | 维持 **core 2.27.2** 锁定；上游 3.5.0 放弃逐架构哈希、菜单补丁断，暂缓同步 |
| `luci-app-ttl` | [kiddin9/op-packages](https://github.com/kiddin9/op-packages) | 上游直取 + 镜像 | `0.0.7-r6`；nft / iptables 双后端 |
| `easytier` + `luci-app-easytier` | [EasyTier/EasyTier](https://github.com/EasyTier/EasyTier) / op-packages | 预编译二进制 + 镜像 | core `v2.7.0`，逐架构 SHA256；仅 x86_64 / aarch64 |
| `homebox` | [XGHeaven/homebox](https://github.com/XGHeaven/homebox) | 上游直取（预编译） | `v0.2.0`；**上游无 LICENSE（All rights reserved）**，2026-11-27 用户明示接受按原样再分发 |
| `luci-app-homebox` | op-packages（上游源头 selfcan，MIT） | 上游直取 + 镜像 | `1.0.1-r4`；三层菜单归组 + `luci-compat` |
| `luci-lib-docker` | [lisaac/luci-lib-docker](https://github.com/lisaac/luci-lib-docker) | 薄 Makefile | `v0.3.4`；已回填校验和 |
| `quartz-runtime-resources` | 本仓库（自研数据包） | 薄 Makefile（数据包） | 运行时下载项与来源登记；随包安装 JSON 清单 |

> 2026-12-05 上游同步轮：bandix 0.12.12、qmodem voip、mosdns r15 已合入并编译；lucky 暂缓。详细台账见 [`docs/FORKS.md`](docs/FORKS.md)。

## 范围与边界

- 不保证所有上游插件与所有机型组合可用；以构建记录与真机验证结果为准。
- 运行时下载资源不承诺镜像；OpenClash 内核等由用户自行上传。
- 上游许可证不清晰或不允许再分发的包，不收录或单独标注。

## 受控 Fork 与镜像

上游是“打包仓库型 / 预编译二进制型 / 多包 feed 型”，或需要 QuartzWrt 适配时：

- fork 到 `quartzwrt` 组织：`main` 保持上游镜像（只 merge、不放自有提交），适配走 `quartz` 分支，发布锁 `vX.Y.Z-quartzN` tag。
- 包内容镜像进本仓库，feed 仍只有 `quartz` / `thirdparty` 两条，锁定沿用 `thirdparty` commit。
- 同步用 [`scripts/sync-mirrors.sh`](scripts/sync-mirrors.sh)（整仓镜像、排除 `.git`，同步后自动应用菜单归组补丁）；补丁失败即硬失败，先 review 再更新。
- 归口：活跃上游的适配版留在本 Feed；分叉深到“再开发”程度时迁 `quartz` Feed 独立包。

运行时资源（核心二进制、规则库等）登记在 [`docs/RUNTIME-RESOURCES.md`](docs/RUNTIME-RESOURCES.md) 与 `utils/quartz-runtime-resources/files/runtime-resources.json`；D8 决策是“不做镜像承诺”，例如 OpenClash 内核由用户自行上传。

## 使用

固件已预置 `thirdparty` Feed。手动安装示例：

```sh
apk update
apk add luci-app-bandix
apk add luci-app-mosdns
apk add luci-app-fancontrol
```

软件源地址：

```text
https://sources.quartzwrt.org/quartz-feed/packages/<arch>/thirdparty
```

## 引入新包

1. 按 `net/`、`utils/`、`libs/` 归类建目录，写薄 Makefile。
2. 锁定上游最新 Tag / commit；首次单包编译后回填 `PKG_MIRROR_HASH`。
3. 完成 TDD §6 准入清单，在 PR 中列出评估结论。
4. 有运行时下载资源的，同步登记运行时资源清单。
5. CI 全量构建通过后合并；受控 Fork 条目同步更新 `docs/FORKS.md`。

## 文档与相关仓库

- [准入与集成规范（TDD）](https://github.com/quartzwrt/QuartzWrt-Builder/blob/main/docs/TDD.md)
- [受控 Fork 台账](docs/FORKS.md)
- [运行时资源清单](docs/RUNTIME-RESOURCES.md)
- [QuartzWrt-Builder](https://github.com/quartzwrt/QuartzWrt-Builder) · [QuartzWrt-Packages](https://github.com/quartzwrt/QuartzWrt-Packages) · [QuartzWrt-Themes](https://github.com/quartzwrt/QuartzWrt-Themes) · [QuartzWrt-App](https://github.com/quartzwrt/QuartzWrt-App)

官网：<https://quartzwrt.org>

## 许可证

本仓库以 GPL-2.0 发布，详见 [LICENSE](LICENSE)。各上游包保留自己的许可证；`homebox` 为 Proprietary（上游无许可证），使用与再分发前请阅读 [`docs/FORKS.md`](docs/FORKS.md)。
