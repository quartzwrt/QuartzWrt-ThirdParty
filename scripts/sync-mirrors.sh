#!/usr/bin/env bash
# 上游 / 受控 Fork → 本仓库镜像同步（TDD §4.7；台账 docs/FORKS.md）
#
# 机制：把各上游（受控 fork 或上游直取）的指定 ref 以「整仓镜像」方式同步到
#       本仓库子目录（exclude .git；可按条目排除不需要的包目录），随后应用
#       patches/<条目>/*.patch 的本地适配补丁（菜单归组等；补丁失败即硬失败，防漂移），
#       feed 由此仍是 quartz / thirdparty 两条——第三方包内容集中在 QuartzWrt-ThirdParty，
#       锁定沿用 thirdparty 的 SHA。受控 fork 仓库保留为「上游跟踪 + quartz
#       适配分支」的改动脉络。
#
# 用法：scripts/sync-mirrors.sh [名称 ...]      （缺省同步全部）
# 同步后：① review `git diff`；② 更新 docs/FORKS.md（上次同步/锁定）；③ 提交。
#
# 映射表：名称|仓库 URL|ref（分支或 tag）|源子路径（. = 整仓）|镜像目标|排除（空格分隔，可空）
#   - qmodem 取 fork 的 quartz 分支（承载 PKG_RELEASE 固定等适配）
#   - bandix 两仓暂无适配，取 main（纯镜像）
#   - mosdns-luci 取受控 fork 的 quartz 分支（整套改名适配：核心 mosdns→mosdns-quartz、
#     二进制/init 同步避让，与基座原版 mosdns 并存零冲突；见 docs/FORKS.md 与坑位 #45）
#   - fancontrol 已进入 QuartzWrt 受控适配（多温度源 + rpcd + Vue 页面 + 仪表盘状态）：
#     本地镜像在 utils/fancontrol/（wp-fancontrol 分支），待推送到 quartzwrt/fancontrol
#     的 quartz 分支并打 v2.3.0-quartz1 tag 后，把下面注释行改成 fork/quartz/tag 再启用；
#     同时移除 patches/fancontrol/001-menu.patch（菜单归组已并入 fork 的 Makefile）。
#     当前暂时移出自动同步，避免上游 v2.2.0 整仓镜像覆盖本地适配。
#     "fancontrol|https://github.com/quartzwrt/fancontrol.git|quartz|.|utils/fancontrol|"
#   - lucky/luci-app-lucky 上游直取（gdy666，一仓两包）；发布锁定以 docs/FORKS.md
#     记录的 commit 为准，跑本脚本会取 main 最新，review diff 后再更新台账
#   - op-packages（KWRT 源集合，~335MB）不纳入全量 clone；新收录包按目录镜像
#     （GitHub API / tarball），锁定记录见 docs/FORKS.md

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

ENTRIES=(
  "bandix|https://github.com/quartzwrt/openwrt-bandix.git|main|.|net/bandix|"
  "luci-app-bandix|https://github.com/quartzwrt/luci-app-bandix.git|main|.|net/luci-app-bandix|"
  "qmodem|https://github.com/quartzwrt/QModem.git|quartz|.|qmodem|"
  "mosdns-luci|https://github.com/quartzwrt/luci-app-mosdns.git|quartz|.|net/mosdns-luci|"
  # "fancontrol|https://github.com/quartzwrt/fancontrol.git|quartz|.|utils/fancontrol|"
  # lucky/luci-app-lucky 暂缓自动同步（2026-12-05 评估）：上游 main 已到 core v3.5.0 且
  # core Makefile 改 PKG_HASH:=skip（违反本仓哈希锁定纪律）+ luci-app-lucky 菜单补丁断
  # （001-menu.patch hunk FAILED）。镜像冻结在 FORKS.md 锁定 69305fe（core 2.27.2-r3），
  # 恢复同步前须先做专项升级轮（恢复逐架构真实哈希 + 重写菜单补丁），届时把下面两行
  # 取消注释（或改为升级后的锁定/tag）。
  # "lucky|https://github.com/gdy666/luci-app-lucky.git|main|lucky|net/lucky|"
  # "luci-app-lucky|https://github.com/gdy666/luci-app-lucky.git|main|luci-app-lucky|net/luci-app-lucky|"
)

want=("$@")
for e in "${ENTRIES[@]}"; do
  IFS='|' read -r name url ref subpath dest exclude <<<"$e"
  if [ "${#want[@]}" -gt 0 ]; then
    keep=0
    for w in "${want[@]}"; do [ "$w" = "$name" ] && keep=1; done
    [ "$keep" -eq 1 ] || continue
  fi
  echo "== $name：$url @ $ref"
  git clone -q --depth 1 --branch "$ref" "$url" "$TMP/$name"
  mkdir -p "$ROOT/$dest"
  ex_args=()
  for x in $exclude; do ex_args+=(--exclude="$x"); done
  rsync -a --delete --exclude=.git "${ex_args[@]}" "$TMP/$name/$subpath/" "$ROOT/$dest/"
  # 本地适配补丁（patches/<entry>/*.patch）：在镜像之后应用，保证「镜像内容 = 上游」
  # 与「菜单归组等适配」互不污染。上游漂移导致补丁失败时**硬失败**——先 review
  # 上游 diff 并更新补丁，禁止直接改镜像目录（下次同步会被覆盖）。
  if compgen -G "$ROOT/patches/$name/*.patch" >/dev/null; then
    for p in "$ROOT"/patches/"$name"/*.patch; do
      echo "   patch $(basename "$p")"
      # --no-backup-if-mismatch：带偏移/fuzz 应用时 GNU patch 默认留 .orig 备份
      # （2026-12-05 实测：bandix Makefile 上游漂移 → .orig 进了机器人 PR #1）
      patch -p1 -d "$ROOT/$dest" --forward --batch --silent --no-backup-if-mismatch < "$p" \
        || { echo "错误：$name 补丁应用失败（上游漂移？更新 patches/$name 后再同步）" >&2; exit 1; }
    done
    # 防御性清扫：任何残余备份/拒绝文件不得进镜像（失败本会 exit 1，.rej 不应存在）
    find "$ROOT/$dest" -name '*.orig' -o -name '*.rej' | while read -r junk; do
      echo "   清扫补丁残留：${junk#$ROOT/}"; rm -f "$junk"
    done
  fi
  echo "   → $dest（$(git -C "$TMP/$name" log -1 --format='%h %s')）"
done

echo
echo "同步完成。变更概览："
git -C "$ROOT" status --short -- . | head -40
echo
echo "提醒：① review git diff；② 更新 docs/FORKS.md（上次同步 / 锁定 commit）；③ 提交。"
