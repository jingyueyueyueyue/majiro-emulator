# Majiro 模拟器

2026-12-04：Android 绘制与字形像素延迟计算、原生 VM 热指令、控制器快捷输入及水仙批量运行时修复已纳入当前来源。`player/android/psp_ellipse_trig.hpp` 保存原椭圆绘制所需的确定性查表，随源码提交。输入、Lua 5.1／LuaJIT 原生 VM 对拍及 GLES 单次画面提交检查分别由既有 `scripts/analysis/` 入口验证；构建和诊断产物按日期归档。Shiori 及水仙直装应用复用同一正式引擎库，直装应用来源位于 Shiori 仓库 `narcissu/`。

一款专为 **Android 手机和平板**打造的 Majiro 引擎视觉小说模拟器，让你在移动设备上也能舒适游玩经典的电脑端视觉小说。

在应用中选择本地游戏目录后，即可直接读取其中的脚本、图片、音频和视频并按原有比例运行。**本应用不内置任何游戏本体，请自行准备游戏文件。**

[下载最新版本（Releases）](https://github.com/jingyueyueyueyue/majiro-emulator/releases)

## 主要功能

- **完整的游玩体验**：
  - 按游戏原有画面比例呈现（支持全屏拉伸 / 等比显示切换）。
  - 支持对话历史记录与语音回放、多槽位存读档及截图预览、自动播放、快进，以及游戏内系统菜单和声音/阅读设置。
- **专为触屏和平板优化**：
  - 支持直接触摸、虚拟鼠标与外接实体键盘。
  - 内置可拖拽的边缘悬浮球，点击即可呼出侧边栏，快捷触发保存、读取、游戏设置、右键返回、Esc、回车、历史翻页等操作。
  - 可随时开启**触屏快捷键面板**（方向键、回车、空格、按住 Ctrl 快进、Shift）。
- **多种语言与翻译方式**：
  - 支持切换 **自动 / 日语原文 / 本地汉化 / 在线翻译** 四种模式，不同模式的存档自动分区隔离，互不覆盖。
  - **在线翻译**：支持自定义 OpenAI 兼容接口地址、模型与上下文句数，API Key 使用系统密钥库加密保存。
  - **原版字体与高清文字**：支持导入个人提供的 `MS Gothic` / `MS PGothic` 私有字体，还原日文原版字体与细描边效果。
- **性能与兼容性优化（v0.5.1）**：
  - 支持 Majiro V1 / V2 / V3 封包与 V1.102–V1.105 等历史版本旧存档自动迁移。
  - 支持超大音频分块流式播放，避免加载大体积 BGM 时内存溢出或闪退。
  - ARM64 平台采用 NEON 像素混合加速与局部纹理刷新，降低画面合成耗时并提升续航。
  - 支持作为 **TyranorNext** 的第三方运行时模块被直接调用启动（包名 `com.tyranor.runtime.majiro`）。

## 项目目录

- `scripts/analysis/test_ruri_scene_publication.py`：从合法 start 和公共点击驱动真实剧情 30 次翻页、读档界面，检查 `pic.mjo` 的五次源线程 yield 准备阶段不提前呈现；已纳入集中验收。VM 在同一宿主 slice 内继续有限的不同 yield 位置，重复轮询位置仍等待下一个 tick，多线程轮转和宿主预算继续生效。
- `scripts/analysis/test_ruri_transaction_replay.py`、`test_ruri_pipeline_trace.py` 与 `ruri_source_session.py`：从《琉璃交错》原始 start 和公共输入驱动标题/按钮/正文，复现按钮高亮在设置透明度前被宿主预算截断并错误呈现的问题；分别记录真实脚本/图元边界与实际像素轨迹，保护用户游戏和存档。已接入集中验收。
- `scripts/analysis/test_transaction_publication.py`、`test_present_delivery.py`：禁用重绘事务的零中途提交、10ms/32ms 有界执行、同 tick 有序回执和失败后禁止成功回执。
- `scripts/analysis/test_deferred_followup.py`、`test_texture_scan_followup.py`、`test_render_followup.py`、`test_single_swap_presentation.py`：页/alpha 缓存依赖、局部 GPU 操作、直接 RGBA 比较、CPU 扫描、字形 FBO 合批及 CPU/GPU 单一 Swap 出口；已接入集中验收。`test_mobile_gles_followup.py --serial` 在指定在线设备执行独立原生 GLES 测试，清理远端临时程序。
- `player/android/direct_pointer.hpp` 与 `scripts/analysis/test_tablet_direct_input.py`：首触点所有权、触控笔、黑边过滤及合成鼠标去重。独立引擎与 Shiori 的 Overlay 保留各自宿主接口，避免整文件同步覆盖正式性能监控生命周期。
- 本轮同输入前后实测由工作区根 `scripts/analysis/summarize_majiro_render_followup.py` 汇总到 `reports/render_followup_20261203.*`；修改前源码、临时夹具和日志归 `archive/2026-12/20261203_render_followup/`。
- `scripts/analysis/test_native_vm.py`、`test_active_thread_scheduling.py`、`test_shiori_runtime_boot.py`：原生热指令双运行时对拍、长期线程调度及正式assets完整启动；`test_gles_integer.py`、`test_video_shared_texture.py`、`test_present_pipeline.py`、`test_render_pipeline_recovery.py` 验证GLES3像素、跨context视频、双线程重叠与失败恢复，已接入集中验收。
- `scripts/analysis/test_p0_lua_performance.py`、`test_frame_publication.py`、`test_render_memory_policy.py`、`test_texture_regions.py`：读标与时间片、跨线程帧所有权、字形内存预算和多矩形纹理上传验证，已接入集中验收。历史 A/B 源码可选；新检出也会运行独立正确性验证。
- `archive/2026-12/`：本轮性能优化前置源码、原生参考夹具及日期日志；前后实测索引见工作区根 `reports/performance_optimization_20261203.md`。Shiori 无缓存构建入口为工作区根 `scripts/build/build_shiori_performance.py`，可用 `--reuse-native` 严格复用已核验且输入未变化的原生库。
- `player/`：模拟器核心代码、Lua 运行时与 Android 客户端源码
- `player/android/yield_budget.hpp`：零时长脚本 yield 的宿主事件轮询预算，限制连续立即恢复的次数与墙钟时长。
- `scripts/build/`、`scripts/analysis/`、`scripts/convert/`：构建打包、自动化真机批测与资源转换脚本
- `localization/`、`resources/`、`reports/`、`archive/`：本地翻译资料、测试报告与运行日志归档
- `references/player/`：固定版本的 Lua、SDL3 与媒体依赖；本隔离工作树从已有恢复目录复用 SDL3 ARM64 库和 Java API，实际路径及哈希由构建报告记录。

本隔离工作树补充了 PSP 移植所需的显式宿主扩展，仍使用标准 MJO 文件与指令格式。控制器、持久化提交回执、UTF-8 原字节对话框、影片播放代次及帧所有权的接口详见 `player/README.md`。它们不属于 stock Majiro ABI；新增支持和组件测试不代表 PSP 移植已完成或已经通过 Android 实机验收。原标准参考检出保持独立。

## 测试过的游戏（17 款）

以下游戏均已在 Android 设备上完成启动、运行或正文翻页测试：

- Amber Quartz
- 僕がサダメ 君には翼を
- Happy Princess
- Idol ☆ Revolution
- 痴漢貴族
- まじかるカナン２
- おーぱんつ
- Reconquista
- ルリのかさね ～いもうと物語り～
- Switch!! ～ボクがナツに想うこと～
- White ～blanche comme la lune～
- Narcissu 姫子篇
- Narcissu アイリス
- Narcissu 1st & 2nd
- Narcissu 菫
- Narcissu Zero
- そして煌めく乙女と秘密^5
