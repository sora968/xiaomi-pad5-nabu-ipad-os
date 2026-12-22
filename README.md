<div align="center">

# Xiaomi Pad 5 (`nabu`) · iPadOS Port

**在小米平板 5（Snapdragon 860 / Adreno 640）上运行原生 XNU 与 iPadOS 16.5 的开源移植研究**

[![Device](https://img.shields.io/badge/Device-Xiaomi%20Pad%205%20(nabu)-orange.svg)](#硬件平台与架构)
[![SoC](https://img.shields.io/badge/SoC-Snapdragon%20860%20%2F%20Adreno%20640-blue.svg)](#硬件平台与架构)
[![OS](https://img.shields.io/badge/Target-iPadOS%2016.5%20(20F66)-black.svg)](#功能支持状态)
[![License](https://img.shields.io/badge/License-MIT%20%2F%20Upstream-green.svg)](#致谢与许可)

[English](README.en.md) · [分支架构](docs/COMMON-MAINLINE-AND-GPU-BRANCHES.md) · [实现路线](docs/IMPLEMENTATION.zh-CN.md) · [开发笔记](docs/DEVELOPMENT-NOTES.zh-CN.md) · [构建说明](docs/BUILD.md) · [驱动优化与真机验收](docs/DRIVER-OPTIMIZATION-VERIFICATION.md) · [098 Apple ID AI 指引](docs/AI-PROMPT-HACKIOS098-APPLEID-LOGIN.md) · [上游致谢](THIRD_PARTY.md)

</div>

---

## 项目简介

本项目探索在 **小米平板 5（`nabu`，Qualcomm SM8150 / Snapdragon 860 + Adreno 640）** 上移植并运行 XNU 内核、原生硬件驱动以及 iPadOS 16.5（20F66）用户态环境。

> **声明**：本仓库仅用于开源技术研究与交流，提供源码、补丁、构建工具与测试文档，**不包含** Apple IPSW/DMG、固件、SDK、Apple 私钥/账号凭据、可直接刷入的完整系统镜像或任何可复制的 FairPlay 密钥材料；FairPlay 相关仅为研究性页面解密补丁与流程记录，需自行合法取得凭据，且不作为默认功能启用。本项目为独立社区研究，与 Apple、小米及 Qualcomm 无隶属关系。

---

## 功能支持状态

| 模块 | 状态 | 说明 |
|---|---|---|
| **系统启动与桌面** | ✅ 正常 | iPadOS 16.5（20F66）稳定进入 SpringBoard 桌面与系统设置 |
| **显示与触控** | ✅ 正常 | 原生显示输出与多点触控交互正常 |
| **GPU / Metal 渲染** | ✅ 双路线可用 | `gpu/hackios`（原生 Metal → IR3 → PM4，80–90 FPS 基线，120Hz 持续优化中）与 `gpu/m2vk`（Metal → Vulkan → Turnip） |
| **Wi-Fi（2.4GHz & 5GHz）** | ✅ 正常 | 2.4GHz 与 **5GHz** 均已正常工作（原生扫描、关联、DHCP、DNS 与 HTTPS 访问） |
| **USB 与数据持久化** | ✅ 正常 | APFS 系统卷/数据卷持久化挂载、USB 设备识别与 AFC 文件传输 |
| **Apple ID / iCloud** | ✅ 正常 | 支持原生设置登录 iCloud、非 ADP iCloud 同步及独立 APNs 推送；已补齐 `AAUIFollowUpExtension` `-7034` 与 `mobile` 目录权限修复（见 [2026-12-19 进度归档](docs/fairplay/PROGRESS-2026-12-19.md)） |
| **App Store** | ✅ 基础可用 / ✅ 离线解密已验证 | 账号登录、目录浏览及 `x86_64` Mac 免 Recovery 方案获取 FairPlay 凭据已完成，纯 `arm64` 设备端 `nabu_fpdec` 离线解密重签已实测（见 [2026-12-19 进度归档](docs/fairplay/PROGRESS-2026-12-19.md)） |
| **常用应用** | ✅ 正常 | Safari 网页浏览、B 站首页与全屏视频播放正常 |
| **120Hz 稳帧与低延迟** | 🚧 进行中 | 轻载可达 120 FPS，重载帧率与触控到显示延迟仍在持续优化 |
| **2FA 受信任设备验证码** | 🚧 进行中 | 已支持收到登录授权弹窗，`akd` 客户端 hook 已就绪，6 位验证码生成算法适配中 |
| **相机 ISP** | 🚧 实验中 | 原生传感器与 ISP 管线仍在研究中 |

---

## FairPlay 与 arm64e 凭据迁移（2026-12）

实验分支 `fairplay-pager` 完成了内核态 FairPlay page pager 与 arm64e → arm64 凭据迁移的可行性验证。**默认配置不启用**，仓库不包含任何账号、凭据或密钥材料。

- **内核补丁**：[`patches/8796/nabu-fairplay-pager.patch`](https://github.com/buhuo666/xiaomi-pad5-nabu-ipad-os/blob/fairplay-pager/patches/8796/nabu-fairplay-pager.patch)（`xnu-8796.121.2`），提供 `/dev/hakios_fp`、`text_crypter_create` hook、每 4 KiB 页 32 字节记录表，以及 `vm_apple_protect.c` 的致命页处理（SIGBUS 而非无限重试）。CI workflow 为 [`.github/workflows/fairplay-pager.yml`](https://github.com/buhuo666/xiaomi-pad5-nabu-ipad-os/blob/fairplay-pager/.github/workflows/fairplay-pager.yml)，产物 `mach.development.bcm2837`（17,278,368 B，SHA-256 `330b7882…`，NABUDYN2 干净基线）。
- **用户态**：[`userland/fpdec/redwood_fpdec.c`](https://github.com/buhuo666/xiaomi-pad5-nabu-ipad-os/blob/fairplay-pager/userland/fpdec/redwood_fpdec.c)（Wave 43），支持内核注册（`--kernel-register`）与离线回退（`--import` / `--bundle`）。
- **凭据链**：设备 e2e 生成 212 B kbsync → VM Music 4-HWBP 替换 → 服务器返回 divbag/keybag → **同一 e2e 会话内**导入 → typed SIDB → probe → 16 B `credential.bin` → `--bundle` 使 `cryptid 1→0`。
- **arm64e → arm64（重点）**：参考设备是 arm64e（带 PAC），nabu 是 arm64（无 PAC）。迁移的是**数据**（`SC Info`/SIDB、`credential.bin`、divbag、keybag），不是代码；真正需要 arm64 版本的是 `fairplayd`、`CoreFP.framework`、probe 与 `nabu_fpdec`。selector 为 `<DSID 低 32 位>:000000NN`，本次命中的是 key index **8**（SIDB `root=8`、`records=7`、2606 B），probe 必须枚举 1–8；导入若离开 kbsync 抓包会话会报 `-42052`。
- **详细文档**：[内核构建记录](docs/fairplay/KERNEL-BUILD-20261212.md) · [arm64e 凭据迁移说明](docs/fairplay/ARM64E-CREDENTIAL-TO-ARM64.md) · [凭据链实测结果](docs/fairplay/RESULTS-20261212-credential.md)。

> 上述内核产物是 host compilation reference，**不是启动包**；启动包由独立流程组装。仓库不提供、也不会请求任何 Apple 账号凭据。

---

## 仓库架构：公共主线 + 双 GPU 支线

为了避免图形驱动迭代与系统级修复互相干扰，仓库采用 **公共主线 + 双 GPU 支线** 结构（详见 [COMMON-MAINLINE-AND-GPU-BRANCHES.md](docs/COMMON-MAINLINE-AND-GPU-BRANCHES.md)）：

```text
main (公共主线：XNU / Wi-Fi / 触控 / USB / APFS / Apple ID / iCloud / APNs)
 ├── gpu/hackios   # HakiOS 原生 Metal -> AIR/NIR/IR3 -> PM4 驱动路线
 └── gpu/m2vk      # Metal -> Vulkan -> Turnip 驱动路线
```

- 除 GPU 驱动外的全部修复统一合入 `main`。
- 两条 GPU 支线独立维护，每次驱动更新均基于最新公共主线构建，未经过真机验收的实验改动不并入默认配置。

---

## 目录结构

| 目录 | 说明 |
|---|---|
| `patches/` | XNU、平台适配、原生硬件驱动与系统服务补丁 |
| `tools/` | 源码准备、构建、校验与分析工具 |
| `userland/` | 用户态兼容桥接、探针与主机单元测试 |
| `experiments/hakios/` | HakiOS 原生图形驱动实验源码 |
| `research/installer-r3/` | 安装器源码与离线回归测试（不含系统载荷） |
| `configs/` | 上游版本锁定与可公开配置 |
| `docs/` | 中英双语实现路线、构建条件、验证记录与发布规则 |
| `scripts/` | 公开树安全审计与主机侧验证脚本 |

---

## 快速开始（主机侧验证）

仅需 **Python 3.11+** 与 **C++17** 编译器（在 Ubuntu 24.04 / Linux 验证通过），无需平板、Apple SDK 或专有固件即可运行公开树审计与主机侧模型测试：

```bash
python3 scripts/audit_public_tree.py
python3 scripts/run_host_checks.py
```

完整系统构建需要自备合法的 SDK、系统供体与本机固件输入，详见 [docs/BUILD.md](docs/BUILD.md)。

---

## 致谢与许可

本项目建立在众多优秀开源社区工程之上，特别感谢 **UniXNU**、**HakiOS**、**UniXNU-nabu**、**Mesa / Freedreno**、**metal2vulkan**、**Project Aloha** 以及 [nx789j-hakios-ios26](https://github.com/GIT-LINCC/nx789j-hakios-ios26)（Apple ID / iCloud / APNs 兼容参考）。完整上游清单与版本信息见 [THIRD_PARTY.md](THIRD_PARTY.md)。

- 本项目原创代码采用 [MIT License](LICENSE) 开源；
- 引用的上游代码继续遵循各自的 MIT / BSD / GPL / APSL 许可证。
- 欢迎交流与贡献，提交前请阅读 [CONTRIBUTING.md](CONTRIBUTING.md)，切勿提交系统镜像、固件、SDK、私钥或个人设备数据。
