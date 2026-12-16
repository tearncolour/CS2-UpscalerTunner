# UpscalerTuner 2.4.10 · NVIDIA 插帧性能与画面审计

2026-12-06 ｜ Cities: Skylines II 1.7.0f1 ｜ Unity 2022.3.71f1 HDRP / DX11 ｜ Streamline 2.14.16 / DLSS-G 310.9.16

**优先修正帧号配对和 SDK 拒帧处理，再拆开动态分辨率的资源分配、配置更新和显示统计。** 两者都能在本地最新发布对应的源码上复现。固定尺寸下，181 帧只配置一次 DLSS-G；只让有效尺寸在两档之间交替，同一段代码配置了 181 次，整个窗口失去倍率采样。相机矩阵的独立数值检查通过。排查慢移时的楼角拖影，应先核对相邻两张真帧到底提交了哪组颜色、矢量和令牌。

[原始结果、实验源码及复现说明](nvidia-2.4.10-evidence.zip) · [RTX 节奏采集脚本](Measure-RtxFramePacing.ps1) · [此前 RX 7900 XTX 审计](插帧深度审计续篇.md)

## 审计对象与证据

| 对象 | 本轮核实 | 可支持的结论 |
|---|---|---|
| 本地最新发布 | `dist/UpscalerTuner-2.4.10.zip`，SHA-256 `97C55425039B6A67E7B7F750EF292F97EEABB0BCCD92F97FDAD0F46CAE52B882`。托管程序集 2.4.10.0。原生桥哈希与项目 native/bin 一致 | 直接加载压缩包中的托管 DLL，项目离线回归 39 项通过。原生控制流实验为同版工程源码重编，探针只为私有 SDK 指针增加一个 friend |
| 本机运行环境 | 物理适配器为 RX 7900 XTX 和 AMD 核显。最新本机启动日志记录的是 2.4.8.0 / AMD。发布包与安装位置的代理、原生桥、托管 DLL 三处哈希不同 | D3D12 WARP 实际资源、跨 API 纹理和受控回调可在本机执行。2.4.10 的 RTX GPU 毫秒、输入到显示延迟、生成帧像素及真实倍率仍待真机采集 |
| 历史 RTX 会话 | 配对的原生和托管日志来自 2.4.0 的 RTX 5070 Ti Laptop，驱动在 SL 日志中记录为 `621.1`，2880×1800 / 120 Hz。独立的 11 时原生日志缺少可配对版本 | 提供真实适配器能力、实际输入尺寸、队列调整及超长帧警告。跨版本差异及硬件加速收益需要同机成对测试 |
| 官方合同 | 工程自带的 2.14.16 头文件，NVIDIA 同版本集成指南；PresentMon 2.6.1 命令行 | 确认 DRS、计数窗口、动态倍率、UI 和 VSync 的含义；脚本解析用包含缺失值和多个交换链的样本验证 |

最新在此指审计时项目中的发布包。归档提供文件级指纹、测试输出和已脱敏的历史日志统计。[发布配置](../../../UpscalerTuner.csproj) · [NVIDIA DLSS-G 指南](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)

## 性能审计

### 1. 动态渲染尺寸让配置刷新和倍率统计互相干扰

探针用 D3D12 WARP 创建真实纹理，调用项目的 `OnMainThreadFrameStart` 和 `PrepareFrame`。输出色始终为 2880×1800，深度与矢量的分配容量始终为 1920×1200。模拟 SDK 每个宿主帧累计两次显示，每次 `GetState` 按 SDK 合同取走该区间的计数。181 帧覆盖两个完整的 90 帧观测窗口。

| 181 个宿主帧 | SetOptions | 配置时 GetState | 周期 GetState | 确认的生成帧 / 倍率 | 深度标签 1920 / 1792 次数 |
|---|---:|---:|---:|---:|---:|
| 2.4.10，固定 1920×1200 | 1 | 1 | 2 | 180 / 2.00× | 181 / 0 |
| 2.4.10，交替 1920×1200、1792×1120 | 181 | 181 | 0 | 0 / 样本未建立 | 91 / 90 |
| 实验副本，相同交替轨迹 | 1 | 1 | 2 | 180 / 2.00× | 91 / 90 |

源码将当帧有效尺寸写入配置缓存键，每次变动重置看门狗的宿主帧计数。配置查询返回的已呈现帧数也没有纳入累计。后端计数为零时，状态页切回“每个成功 armed 的 Present 增加一帧”，动态 FPS 估算还允许使用 `baseFps × 6`。同一页面混合了估算与 SDK 确认值；界面的顺滑读数可能掩盖实际停顿。实验副本仅在 DRS 组设置活动标记，保留真实的逐帧标签，以固定分配尺寸描述资源，在测试区间内选择 1856×1160 作为稳定处理尺寸。表内的 180 是模拟已呈现计数推导值。[后端配置与计数](../../../native/bridge/FgBackendDlss.cpp) · [状态页数据来源](../../../native/bridge/FgProxySwapChain.cpp) · [官方 DRS 合同，第 10 节](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md#100-dlss-g-and-dynamic-resolution)

**建议实现。** 从渲染管线传入“当前为 DRS”、物理分配边界和本帧有效矩形。固定比例 DLSS 保持 DRS 关闭。真正启用 DRS 时，稳定颜色输出和处理目标，在 tag 中逐帧更新深度/MV 的有效矩形。把每一次成功的 GetState 汇入同一统计器，给状态页增加计数来源、最后一次采样的帧号和数据年龄。分屏、显示器切换或整个输出分辨率变化仍须重新配置。验收时连续运行固定、两档交替、五档循环以及主动改变输出分辨率四条轨迹。

### 2. 六槽环会把某些 DRS 轨迹放大成逐帧跨 API 分配

用同一 WARP 适配器创建 D3D11 和 D3D12 设备，在六槽上调用正式的 `SharedTexture::Ensure`，实际创建深度 R32F、矢量 RG16F、UAV 和共享句柄并在 D3D12 打开资源。每组 181 帧，三轮轮换执行顺序，计数包含初次填满六个槽。

| 输入宽度轨迹，16:10 | 每轮创建数 | 含义 |
|---|---:|---|
| 固定 1920 | 12 | 六槽各分配一对 |
| 1920 / 1792 交替 | 12 | 同一个槽每六帧再次访问时总能命中同一尺寸，上一节的 181 次配置在此轨迹仍会发生 |
| 1920 / 1888 / 1856 / 1824 / 1792 循环 | 362 | 每次复用的槽都遇到另一尺寸，两个资源都重建 |
| 同样五档，按最大容量分配 | 12 | 在本次压力轨迹中省去 350 次创建 |

五档精确分配时，每帧两次 Ensure 的 WARP **CPU 墙钟 P95 为 0.58–1.33 ms**；计时只包含分配接口及其返回，不含游戏渲染或 DLSS 推理。RTX 上要重新测驱动建纹理、打开句柄及等待时长。生产实现应同时修改 normalizer 常量、dispatch 范围和 Y 翻转基准，三者当前依赖目标纹理尺寸。验收要在有效矩形外写入哨兵色，以最小尺寸、高宽奇数、动态伸缩往返核对最外一行和一列。已有槽 release fence 仍应控制资源复用。此例若六槽全部按最大值持有，和全部按最小值持有相比，多占约 13.59 MiB。[共享纹理与归一化实现](../../../native/bridge/FgSharedResources.cpp) · [捕获环](../../../native/bridge/FgProxySwapChain.cpp)

### 3. 先算桥的固定成本，再在 RTX 上找最高的 GPU 阶段

按历史 5070 Ti Laptop 的几何计算，令 D = 2880×1800、R = 1920×1200，最终色与 UI 按每像素 4 字节计。桥持有一张本地最终色、四张共享最终色。六个输入槽每槽持有 8R 字节的深度与矢量，以及按模式启用的 HUDLess 和 UI。下表是所有槽已使用后的纹理有效载荷，未计对齐、驱动压缩、Unity 原始资源、真实交换链、模型和 SL 内部克隆。

| 桥资源或操作 | 理论量 | 应测项目 |
|---|---:|---|
| HUD 差分，5×4D + 6×(8R + 4D) | 323.00 MiB | DXGI local budget / current usage、热身后驻留和页面迁移 |
| 显式 UI，额外六张 RGBA8 | 总计 441.65 MiB，增量 118.65 MiB | UI draw/copy、SDK 重合成耗时、图标透明边缘 |
| 最终色两次 CopyResource，两读两写 | 79.10 MiB / 真帧；60 真帧时约 4.98 GB/s 逻辑流量 | 在 D3D11 copy、共享 fence、D3D12 copy 分别打点；GPU 时间戳异步读取 |
| 若 UI 输入和 SDK 格式都允许独立 R8 alpha | 六槽 29.66 MiB，较 RGBA8 少 88.99 MiB | 原 UI 仍为 RGBA 时要算提取 alpha 的读写；另验菜单检测和多层透明 UI |

先分别记录 GPU timestamp、CPU 录制时间和 wait。分页和跨适配器复制可增加尾延迟，逻辑字节数不能换算成某张 RTX 的耗时。比较归一化 kernel 的 1/2/4 像素每线程时，固定输入，记录 GPU 时长、有效带宽和边界像素哈希。仅在颜色格式、sRGB 解释、尺寸、方向和覆盖区域全部相同时评估直接复制。测单拷贝方案时，须另验 Unity backbuffer 的视图、资源归属、resize 和失败返回后的恢复。[桥接拷贝与资源分配](../../../native/bridge/FgProxySwapChain.cpp) · [NVIDIA UI 标签合同，第 5 节](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)

### 4. Reflex 限帧、看门狗和真实 RTX 日志

- **限帧失败被缓存成成功。** 将 Reflex 限帧设为 60，注入拒绝，实测两帧只调用 setter 一次，请求 16667 µs，`HandlesBaseFpsCap` 仍为真。上层随后跳过基础帧节奏控制。应分开保存请求值、SDK 接受值和生效代次；错误限频重试。固定倍率下可以临时由一个限帧器接管，动态 MFG 下优先恢复 Reflex，或明确退回固定模式，避免并行限帧。[限帧资格](../../../native/bridge/FgBackendDlss.h) · [Reflex 指南](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideReflex.md)
- **合法 1× 可以触发硬恢复。** 在固定倍率、显式 UI、状态 eOk、每次只报告 1× 的 200 帧模型中，后端调用一次关闭，13 帧返回未 armed。真实 SDK 在全屏菜单覆盖时允许暂停生成。当前健康检查只看到累计显示数，无法区分菜单、过载丢帧和设备失效。应向检查器传入菜单、前台、负载和转换原因，只对可连续复现的异常升级硬恢复；资源回收路径等待 fence 的代码上限为 2000 ms，本轮未在 RTX 上测得该阻塞。[看门狗与队列排空](../../../native/bridge/FgBackendDlss.cpp) · [官方菜单检测，第 6.5 节](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)
- **120 Hz 笔记本已有真实长帧。** 2.4.0 会话持续约 395 秒，SDK 报告支持最高 4× 和 Dynamic MFG。首个 Present 请求 sync=1、fs=1；首次捕获有效渲染 1920×1200，输入纹理分配为 2880×1800。日志记录 2,886 次最大排队长度调整，目标值在 1–6，14 次超过 100 ms 的 SDK 定时器重置，其中 13 次晚于托管层报告的 41 秒预热结束。另有 extent 和资源 alignment 警告。这些计数不能给出整段 P99，也不能把长帧归因于调队列或 GPU 推理。2.4.10 已过滤高频 INFO，警告仍会写盘；复测时应按秒聚合变量并对齐 ETW。另一份未标版本的 11 时日志出现两次重复升级接口错误，单列在证据摘要中。[日志过滤](../../../native/bridge/FgBackendDlss.cpp)
- **请求倍率、请求刷新率和实际显示分开记录。** 本版 Dynamic 在 120 Hz 请求 117，在 60 Hz 请求 60。SDK 的 Dynamic 模式自行选择倍率，忽略固定倍率字段；VSync 生效时还会自行选择显示目标。历史首帧 sync=1 不能证明整场都在按 117 FPS 输出。应记录实际 PresentMode、SyncInterval、VRR、驱动覆盖和显示拓扑，尤其是 Optimus 内屏与独显直连外屏。[NVIDIA Dynamic MFG 与 VSync，第 6.3、22 节](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)

## 画面审计与防粘滞建议

### 5. 帧号错配比提高锐化强度更值得先修

捕获给出 100、101、102，主线程环内预先只有 101、102。2.4.10 依次把常量写给令牌 **101、102、102**；第三次通过捕获号重新申请令牌。正常对照中，丢弃旧 100 后的捕获 101 正确命中 101。行进中的车头或横移楼角若用错曝光时刻的运动与标记，存在局部停住再跳的风险；试验验证了配对错误，像素后果须在 RTX 上抓取。记录 `mainId/captureId/uiId/SL token/Present序号`，以同一标识关联输入、marker 和错误。[帧首与捕获配对](../../../FrameGen/FrameGenCapturePass.cs) · [原生令牌环](../../../native/bridge/FgBackendDlss.cpp)

实验副本遇到未来令牌便保留队列，三次结果为 **跳过、101、102**。发布修复要覆盖已经开启 FG 的上一帧：在该次 Present 前明确暂停生成或按 SDK 合同清空无效标签，保留干净的原始最终色；下一组连续、有效输入重新开始历史。仅从 `PrepareFrame` 返回 false 不能证明 SL 已切到 eOff。分别注入常量失败、标签失败、DLSS-G 配置失败，本版返回 **true、true、false**。建议在前两处核验返回值，按原因记录计数。另做“已开启 → 失败 → 成功”的真实呈现回归，核对过期输入、渲染线程 marker 和资源释放 fence。[SDK 资源有效期与常量](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)

### 6. 相机重投影已经足够精确，下一步核对实际输入坐标

直接调用发布 DLL 的矩阵函数，以独立世界点投影为真值，做当前→上一帧和反向检查。每个条件 45 个点，深度 12–1500，覆盖 2880×1800 和 3840×2160。8 km 固定相机接近零误差，50 km 原点附近平移、旋转、变焦和非对称视锥叠加时，两方向最坏 **0.000062 输出像素**；reset 后得到单位变换。故意在静止相机两次投影里放入相反的半像素 jitter，则产生 **1.00 像素**假运动。该负对照量化了重复抖动的影响。游戏的 Transform 已是 float，试验覆盖的是传入参数后的矩阵运算精度。

本机 HDRP 程序集（SHA-256 以 DD508A76 开头）在更新视图时取 camera.projectionMatrix，将抖动加到用于绘制的一份矩阵，另用原投影计算 nonJitteredViewProjMatrix。该路径两处使用 renderIntoTexture=true。模组取 camera.projectionMatrix 时使用 false，并同时对 HUDLess、深度和 MV 做 Y 归一化。这个实现差异需要组合验证，当前证据没有显示游戏重复加 jitter。固定相机冻结车辆，交替零 jitter 与正常 TAA；再沿街道向上、向右各平移八个输出像素，逐帧回读深度/MV/颜色四角，以像素比对方向、有效视口、半像素偏移和运动是否已含相机。沿用 SDK 深度分离阈值 40 作为首个对照，避免一开始同时更改 Y 符号、阈值与 jitter。[矩阵与输入采集](../../../FrameGen/FrameGenCapturePass.cs) · [常量和运动矢量缩放](../../../native/bridge/FgBackendDlss.cpp)

### 7. 按画面症状做对照

| 症状与场景 | 单变量试验 | 判据和对应改进 |
|---|---|---|
| 慢速平移，楼角、路灯或铁轨停一下再跳 | 固定真帧间隔和相机轨迹，关 FG 建基线，再开固定 2×，最后在支持设备上测 3×、4× | 跟踪不遮挡的高对比边。若两真帧横移 8 px，匀速 2× 中间应约在 4 px，4× 在 2/4/6 px。按真实显示时间修正期望位置，用最大停留时长、边缘位移残差 P95 和重复位置次数量化 |
| 车从桥墩后驶出，车尾或栏杆带旧轮廓 | 同机位抓 HUDLess、深度、MV、真帧以及显示输出；分别遮罩前景和新显露背景 | 检查深度顺序和运动归属，记录新显露区域恢复到真帧边缘所需的显示帧数。若关闭 FG 后的真帧已有拖影，先在相同基础帧率比较 DLSS SR 固定预设与原生 AA，再调 FG。过强锐化会放大双边 |
| 菜单文字、道路标签、半透明气泡拖尾 | HUD 差分与显式 UI 同轨迹对比，并测试缺一帧 UI、菜单覆盖、淡入淡出 | 本版 NVIDIA 保留 Unity 最终 Blit，显式路径另交 HUDLess 与 UI。探针中 UI 消失时 tag 从 4 降至 3，重合成由开转关，两帧均继续呈现。核对缺图时清除上一帧可选标签，比较文字静态 ROI 的亮度误差和边缘重影；R8 alpha 方案另验全屏菜单检测 |
| 切镜、载入或 Alt+Tab 返回后全屏粘上一视角 | 保留前后各两张真帧及所有中间显示帧，刻意让一次捕获槽耗尽、一次 SDK 拒帧 | 旧相机元素不得出现在新视角。当前托管层在取到空槽前已消费待 reset 标志、更新部分相机状态；将 reset 锁存到成功投递，再追踪至原生实际接受。失败期间显示干净真帧，记录第一次可用生成帧的帧号 |
| 显示 FPS 高但镜头拖手 | 固定存档与显示模式，分别做固定 2×、4×，记录真帧、显示间隔和输入标记 | 以 120 Hz 且手动选择 Auto VRR 的固定倍率为例，代码算出的基础上限分别为 58.5、29.25 FPS，相机更新间隔约 17.1、34.2 ms。默认基础限帧是关闭。2× 真帧 P99 已不稳定时，优先提高基础更新率；记录端到端延迟判断手感 |

工具采集不到可靠 FrameType 时，用已知轨迹和高速相机或能保留显示端生成帧的外部采集判断重复帧。普通游戏截图通常只含真帧。通过高帧率无 FG 的同轨迹输出建立参考，分别报告真帧、生成帧和遮挡区；全屏 SSIM 平均值容易淹没单条路灯的拖影。[晚到的 UI 与最终 Blit](../../../Patches/FrameGenUiBlitPatch.cs) · [捕获和 reset 时序](../../../FrameGen/FrameGenCapturePass.cs)

## RTX 真机复测与上线顺序

1. **先复现 5070 Ti Laptop。** 对齐旧日志的 2880×1800、120 Hz、1920×1200 有效渲染、HUD 差分、Dynamic MFG、Reflex LowLatency，再建立同存档的 FG 关闭、固定 2× 基线。检查游戏实际加载 2.4.10.0、代理/原生桥哈希和 `activeBackend`。记录 NVIDIA 驱动、HAGS、NVIDIA App 覆盖、MUX/外接屏、VRR/VSync、交流供电与功耗模式。历史首个输入分配等于输出尺寸，一个截图不足以证明整段都在 DRS。
2. **按能力扩展。** RTX 40 在 SDK 报告只支持插入一帧时测 2×；RTX 50 逐项增加固定 3×、4×及 Dynamic。探针给出的固定上限映射是 SDK 可插 1/3/5 帧时本版最多请求 1/3/3 帧，动态模式有自己的合同。RTX 20/30，以及 DLSS-G 初始化失败后实际启用 FSR 的 NVIDIA 机器，单独做 DLSS SR + FSR FG 对照，并记录 fallback 原因。若使用 FSR4 超分叠加 DLSS-G，还应检查独立的 FSR4 排队保护是否仍把 maxQueuedFrames 设为 1。[后端选择与固定限帧](../../../native/bridge/FgProxySwapChain.cpp) · [队列保护条件](../../../Patches/UpscalerRuntimePatch.cs)
3. **每组测三个窗口。** 同存档、同交通密度和镜头轨迹，预热结束后每次 60 秒，A/B 与 B/A 交替，至少三次。分别测大城模拟受限、GPU 受限和 UI 开合；把载入、切屏另记为过渡样本。一次只改 DRS、HUD、倍率或限帧中的一项。报告每轮的真帧间隔与显示间隔 P50/P95/P99、>33.3 ms 显示停留数、SDK 实际倍率、GPU busy、local budget 和可获得的输入延迟。预热、供电和录屏开销写在同一行。
4. **先验证正确性，再认领收益。** 配对、拒帧、reset、限帧所有权是第一批改动。第二批验证 DRS 配置与共享纹理池，在两档和五档变化时 SDK 配置次数应随策略变化而变，显示计数可与同窗真实宿主帧对齐。最后做 UI alpha 及 kernel A/B；同时改善目标组的 P95/P99、保持基础帧率和像素对照，才计入 RTX 性能收益。允许 1× 的菜单不应自行触发硬恢复。历史日志的 100 ms 警告作为独立回归指标。

采集脚本支持 PresentMon 2.6.1；下面两条命令分别执行实时采集和离线解析。它按 PID 和交换链分别输出各列的有效样本、缺失样本、最近秩百分位、FrameType 原始分类；`DisplayedTime=NA` 单列。缺失指标留空或标记样本数为零。CPUFrameTime、MsBetweenPresents 和显示端停留是不同口径；主机应用的单个 Present、出现在 CSV 的未分类帧、以及 SDK 生成帧之间均不能直接画等号。关 FG 的对照按原生基础路径标记；该模组的主线程 Reflex 通知本身也受 FG 开关控制，独立 Reflex 基线需另证标记实际发送。[PresentMon 字段](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md)

```powershell
.\Measure-RtxFramePacing.ps1 -PresentMon C:\Tools\PresentMon.exe -Seconds 60 -Scenario '5070TiLaptop-120Hz-Fixed2-Hudless' -OutDir .\rtx-fixed2-run1
.\Measure-RtxFramePacing.ps1 -Csv .\rtx-fixed2-run1\frames.csv -Scenario 'offline-check' -OutDir .\rtx-fixed2-recheck
```