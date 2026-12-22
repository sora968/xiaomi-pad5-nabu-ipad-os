# Xiaomi Pad 5 (`nabu`) 驱动完整性优化与真机验证指引

本文档记录面向 **1% low 帧稳定度、Adreno 640 图形吞吐、以及亮屏/锁屏待机功耗** 完成的全链路驱动补齐与优化，并提供逐项真机验收与 `boot-arg` / 环境变量二分开关。

---

## 一、本次补齐的 5 大驱动子系统

### 1. HakiOS Metal 渲染热路径（CPU 提交开销 + 1% Low 帧抖动）
- **默认开启 `H022` 全部热路径特性**（`experiments/hakios/src/features.hpp`：`H022_DEFAULT_MASK = 15`，包含 `Split | Handles | Descriptors | Transport`）。
- **同 CommandBuffer 跨 Pass 轻量切换**（`experiments/hakios/src/render.cpp`、`command.hpp`、`compute.cpp`）：同一 CommandBuffer 内第 2..N 个 RenderPass 跳过 110+ 个静态寄存器、32 路 VFD 清零、`HLSQ_INVALIDATE_CMD` 与冗余 `CP_WAIT_FOR_IDLE`，单次后续 Pass 指令词数从 `565` 降至 `391`（含前序 Pass 收尾）。
- **减少 GMEM/Sysmem 探测震荡与提交锁竞争**（`experiments/hakios/src/command.cpp`、`adaptive024.hpp`）：
  - `kLikeRetry` 探测间隔由 `128` 提升至 `512`（大代价差时退避 512 次，消除周期性探针掉帧）。
  - `kRecentSurfaces` `4 -> 16`，`kSpareStreams` `4 -> 8`。
  - `CommandQueue::submit()` 活跃帧无锁复用缓存 `observedFaults_`，消除高帧率下额外 IOKit 内核往返。

### 2. Adreno 640 硬件 LRZ + UBWC 压缩扩展
- **UBWC 默认扩展至 CoreAnimation 离屏渲染目标 + sRGB 纹理**（`experiments/hakios/src/texture.cpp`、`plugin/HakiosMetalCA.m`）：
  - `hm_compress_rt_ok()` 默认启用（可通过 `metal_ubwc_rt=0` 或 `metal_noubwc` 关闭），使全屏 Backdrop / Blur 离屏渲染目标启用 TILE6_3 + UBWC 压缩，大幅降低 LPDDR4X 带宽占用。
  - 新增 `RGBA8Unorm_sRGB` / `BGRA8Unorm_sRGB` 原生 UBWC 支持。
- **Adreno 640 硬件 LRZ（Low-Resolution Z）**（`experiments/hakios/include/hakios-metal/lrz.hpp`、`texture.cpp`、`render.cpp`、`fake_gpu.cpp`）：
  - 完整实现 A640 LRZ 分块布局（1x `8x8` / 2x `8x4` / 4x `4x4` / 8x `4x2`，256B 对齐 pitch、16-tile 对齐高度、512B 硬件 Fast-Clear 缓冲）。
  - 深度缓冲按需懒分配 LRZ BO，清屏深度为 `1.0`（正向 Z）或 `0.0`（反向 Z）时发射 1-word 硬件 `LRZ_CLEAR` 事件。
  - 逐 Draw 状态机跟踪方向（`LESS/LEQUAL` vs `GREATER/GEQUAL`）、自动切换 `EARLY_LRZ_LATE_Z`（alpha-test/`discard` 只读早剔除）、遇到模板写入/遮挡查询自动安全避让、方向翻转或非单调深度写入时立即失效。

### 3. Adreno 640 全 4 档 GMU HFI 动态调频调压（DVFS）+ 锁屏 GX 休眠
- **5 级 HFI 性能/带宽表**（`patches/nabu-gpu/NativeAdrenoA6xxPower.cpp`、`NativeAdrenoA6xxPower.h`）：
  - 保留原有 2 项 `enableCx()` 以维持兼容性；新增 `enableCxMultiOpp()` 装载完整 4 档工作点（`off + 257 / 499.2 / 585 / 675 MHz` 与对应 DDR 带宽投票）。
- **运行时 HFI DVFS + Dekker 并发防竞态保护**（`patches/nabu-gpu/NativeAdrenoA6xxGmu.cpp`、`NativeAdrenoService.cpp`、`NabuGpuPowerPolicy.h`）：
  - 负载骤增（帧耗时 `>= 7.2ms` 或队列积压）单周期瞬间拉升至 585/675 MHz，负载回落后阶梯式降频。
  - 锁屏空闲后降频至 257 MHz 并释放 `keepAlive(false)` 允许 GX 域掉电，同时将 `adreno-a640` 轮询间隔由 `10ms` 降至 `50ms`（待机唤醒频率降低 5 倍）。
  - `writeWptr` 与 `gmu_.poll()` 通过原子 Dekker 屏障互锁，确保后台提交时 GX 先唤醒且 AHB Fence 释放后再写 `CP_RB_WPTR`，杜绝锁屏后台提交触发 AHB 超时或总线异常。

### 4. 内核 GPU 调度器显示关键路径优先级继承
- **Display-Urgent 优先级调度**（`patches/nabu-gpu/NativeAdrenoScheduler.cpp`）：
  - 在不改动任何用户/内核 ABI 结构体、严格维持同队列 FIFO 与依赖顺序的前提下，优先发射阻塞当前显示扫描（`NativeAdrenoSurfaceRead::writers`）的合成任务及其上游生产者任务，缓解后台重载任务抢占导致的桌面/应用 1% low 掉帧。

### 5. CPU 3 档快速升频 + 锁屏 DPU VBlank 中断门控
- **CPU 3 档 DVFS**（`patches/nabu-power/NabuCpuFreq.h`、`NabuCpuFreq.cpp`）：单样本突升（`55%` → MID，`80%` → HIGH）、逐级平滑降频（`HIGH -> MID -> LOW`）、动态轮询周期（活跃 `8ms` / 空闲 `24ms` / 锁屏 `100ms`），并联动背光开关。
- **锁屏 DPU VBlank 中断暂停与唤醒重对齐**（`patches/nabu-display/NabuDpuDisplay.cpp`、`NabuBacklight.cpp`）：
  - 灭屏时调用 `NabuDpuVBlank::pauseForHandover()` 屏蔽 GIC115 与 DPU VSync IRQ（消除 120Hz 锁屏空转中断唤醒 CPU）；亮屏时调用 `resumeAfterHandover()` 无缝重对齐帧计数器，无跳帧/断层故障。

---

## 二、安全回退与二分开关一览

所有新增优化均默认开启，且支持通过 `boot-args` 或环境变量独立关闭，便于真机 A/B 对比与排障：

| 子系统 | 默认状态 | 关闭（回退）方式 | 作用范围 |
|---|---|---|---|
| CPU 3 档 DVFS | 需 `nabu-cpufreq=1` 启用 | 移除 `nabu-cpufreq=1` 或设 `nabu-cpufreq=0` | XNU 内核 |
| GPU 4 档 GMU DVFS + 锁屏 GX 休眠 | **开启**（`nabu-gpu-dvfs=1`） | `boot-args` 加入 `nabu-gpu-dvfs=0` | XNU 内核（回退单档 2-entry 表） |
| 锁屏 DPU VBlank IRQ 休眠 | **开启**（`nabu-dpu-sleep=1`） | `boot-args` 加入 `nabu-dpu-sleep=0` | XNU 内核 |
| CoreAnimation 离屏 RT UBWC 压缩 | **开启**（`metal_ubwc_rt=1`） | `boot-args` 加入 `metal_ubwc_rt=0`（或 `metal_noubwc` 关全部 UBWC） | `HakiosMetalCA` 插件 |
| Adreno 640 硬件 LRZ | **开启** | `boot-args` 加入 `metal_nolrz` 或环境变量 `HACKIOS_LRZ=0` | `hakios-metal` 核心 |
| `H022` 热路径特性掩码 | **开启**（`15`） | 环境变量 `HACKIOS_DRIVER022_MASK=0` | `hakios-metal` 核心 |

---

## 三、主机侧全量仿真验证记录

在无真机环境下已通过以下仿真与单元测试（全部零告警、零失败）：

1. **HakiOS Adreno 640 `FakeGpu` 仿真测试（200/200 PASS）**：
   - `pm4_test` (5/5)、`a6xx_test` (20/20)、`command_test` (16/16)、`ubwc_test` (8/8)、`texture_test` (27/27)、`render_test` (124/124，含端到端 Sysmem/GMEM 硬件 LRZ 激活、只读测试与方向翻转失效验证)。
2. **真实生产代码硬件仿真测试（全部 PASS）**：
   - `NativeAdrenoA6xxPower.cpp` + `NativeAdrenoA6xxGmu.cpp` 完整 SM8150 Command-DB / AOP / RPMh / HFI Mock：验证 stock 2-entry 兼容、5 级 multi-OPP 运行时 HFI 投票与 Dekker GX 防竞态唤醒。
   - `NabuDpuVBlank.cpp` 真实寄存器引擎：验证灭屏抑制 1200 帧（10 秒 120Hz）零 IRQ，亮屏重对齐无计数断层。
3. **CI 集成主机测试（`scripts/run_host_checks.py`，`/W4 /WX` & `-Wall -Wextra -Werror`）**：
   - `all-use-tracker`、`quad-classifier`、`geometry-control`、`kernel-backing-cache`、`gpu-power-policy`、`scheduler-priority`、`dpu-vblank-sleep`、`adreno-lrz-policy`、`cpu-freq-policy`、`common-auth-policy`、`adb-bytes`、`audit_public_tree.py`。

---

## 四、真机验收步骤（接入平板后执行）

1. **重建并刷入最新内核与 `HakiosMetalCA` / `libhakios-metal` 产物**（按 [BUILD.md](BUILD.md) 流程）。
2. **启动日志核对**：
   - 确认 `NativeAdrenoGmu: stock OPP acknowledged ... levels=5`（表示 4 档多工作点表装载成功）。
   - 确认 `NabuCpuFreq` 与背光状态联动正常，无 `NativeAdrenoCp: WPTR acknowledgement timed out` 或 `GX wake timed out`。
3. **1% Low 帧验收（亮屏）**：
   - 桌面快速滑动、控制中心展开/收起、多任务切换、B 站 / Safari 滚动及 3D 应用场景，开启 `metal_fps=1` 对比 1% low 帧与单帧 GPU 耗时。
   - 若某应用出现画面异常，可用上表二分开关定位（优先测 `metal_nolrz` / `metal_ubwc_rt=0` / `nabu-gpu-dvfs=0`）。
4. **锁屏待机功耗验收**：
   - 亮屏切锁屏静置 10–30 分钟，检查电量百分比掉电速率、亮屏唤醒是否瞬时无黑屏卡顿、唤醒后 `DPU VBlank` 帧率是否立刻恢复 120Hz。
