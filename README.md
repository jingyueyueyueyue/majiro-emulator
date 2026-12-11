# Majiro 模拟器

2026-12-12 已读与后台写盘：正文按原版脚本行指令维护已读位图，有原生行号的脚本不再同时记录每条文本指令的字符串偏移。兼容旧档，只有被当前源哈希和原生位图证明覆盖的重复标记才在空闲边界分批移除。系统档按脏字段和有界位图叶增量提交，最多 16 叶合成一个对象，未变字段及索引复用；没有变化时不调用存储接口。移除每 2 秒全量刷新，改为脏数据在稳定阅读／界面等待边界、距上次定时提交至少 30 秒时发布；显式保存、后台和正常退出及时提交。旧内联／位图／分片格式均可读，索引发布失败保留旧档和待重试变更。`test_lua_vm_save_scheduling_20261210.py`、`test_player_readmark_owners.py`、`test_save_maintenance.py` 已纳入现有集中验收及 Shiori 主构建；桌面耗时不能代替 Android 采样。

2026-12-12 按钮输入：对照原版补齐 `$mk_read`、`$mk_stat`、`$mk_wait` 的 PageUp／PageDown／键 147 掩码，`$mk_unwait` 等待输入释放并清理边沿，区域默认回调及 SDL 宿主补齐中键。两份运行时分别修复，不覆盖旧基线其他功能。`test_area_keyboard_defaults.py` 执行原版 x86 与双 Lua 对照，`test_emulator_sdl_input.py` 校验生产事件循环，均由现有集中验收和 Shiori 正式构建执行。

2026-12-11 菜单输入：`areaevent_check` 处理方向键时消费该次按下边沿，选中目标在离开／进入两个回调之间保持，直到新的指针移动或点击接管。修复方向键松开后仍循环切换按钮、预览闪烁并连续播放菜单提示音的问题。回归合并至 `scripts/tests/test_menu_focus_semantics.py`，并由 `test_compact_area_callbacks.py` 在 Lua 5.1／LuaJIT 上校验，接入现有集中验收和 Shiori 正式打包门禁。

2026-12-10 转场性能：`modify` 对同页、同坐标、1:1 原尺寸、无旋转的 32 位无蒙版恒等请求跳过整页快照，GPU 分派不再为这种无像素变化的请求物化显示列表；零旋转仿射合成将纵向逆映射与源行边界提升到行外，保留原除法、`floor` 和混合顺序。`scripts/tests/test_modify_inplace.py` 以禁用快速路径的同一生成物为基线，覆盖恒等、独立双页、蒙版、透明度和 GPU 物化对拍，并按 SUMIRE `transit.mjo@0x1b6/0x3b2` 的真实跨页缩放形状记录前后中位数与 P95，已纳入集中验收和 Shiori 构建。结果为桌面微基准，不冒充 Android 实机帧率。

2026-12-10 SUMIRE 读档：无元表存档克隆会丢失紧凑脚本的 `positions` 惰性索引，恢复 checkpoint 前现在重建完整偏移表，避免 `chat.mjo` 的 `checkpoint source position missing`。`scripts/tests/test_sumire_checkpoint_positions.py` 使用真实 SUMIRE 字节码在 Lua 5.1／LuaJIT 双路径重放，已纳入集中验收和 Shiori 构建。

2026-12-10 后续：SUMIRE 存档菜单的隐藏导航项会请求 `0×0` 画页。`$page_create`／`$page_create_withalfa` 现按原 EXE 诊断后的继续路径，将非正整数尺寸提升为 1，并保留类型、上界与内存预算检查。`scripts/tests/test_page_dimension_normalization.py` 执行原版两种创建器与双 Lua 的 42 组对照，已纳入集中验收和 Shiori 构建；工作区真实菜单回放覆盖 19 个可见控件和两个隐藏导航项，避免只检查菜单打开而遗漏悬停回调。

2026-12-10：修复 SUMIRE 存档菜单缩略图绘制因 `$sprite_tl_set(-1)` 被错误拒绝而中断的问题。像素合成保留原版有符号透明混合及蒙版边缘处理；`scripts/tests/test_sprite_negative_transparency.py` 执行原 EXE 的 12 组 RGB 对照，并经 Lua 5.1／LuaJIT 重放平板的精确 paste 命令，已纳入集中验收和 Shiori 正式构建门禁。专项输出归入日期 `archive/`，当前结果为 `reports/sprite_negative_transparency.json`。

2026-12-09：恢复 `$movie_wait` 的鼠标跳过参数（缺省 1，0 禁止，非零允许）和正式模式 Escape＋Backspace 组合键。等待优先处理影片输入，结束时清除点击，保留原脚本对首次播放和 PSP 控制器的管理。`scripts/tests/test_movie_wait_skip.py` 已纳入统一验收及 Shiori 打包检查，对照原版 x86 的 192 组实际执行结果。

2026-12-05：历史重绘按原脚本的逐行 `CONSOLE_WROTE` 回调提交可见文字，修复《琉璃交错》从日志返回正文消失。`scripts/tests/test_ruri_history_return.py` 已纳入统一验收，使用真实原生像素对比并覆盖日志入口、快捷键、连续进出和继续翻页；测试在电脑后台执行。

2026-12-05：汉化补丁声明的私用区字节映射优先于原生字符串兼容转义，修复新增汉字被绘制为半宽的问题。`scripts/tests/test_translation_alias_bytes.py` 对正式琉璃补丁执行 Lua 5.1／LuaJIT 全量替换、正文、回看和可移植保存检查，已纳入统一验收。

2026-12-04：优化画面提交、字形绘制和剧本执行，减少重复渲染与数据复制，加快输入响应、存读档和历史记录处理。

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

- 2026-12-10 存档职责与文件开销优化：`player/runtime/majiro_save.lua` 写入 `storage_format=4`，当前系统变量和注册表只由系统档持有，已读信息仅保留系统档尚未覆盖的旧槽标记；小图形页合并为有界批次，仍保存完整回看及必要动态像素。原格式 3 在正常维护中逐槽原子迁移。`scripts/tests/test_save_slot_compaction.py` 验证 Lua 5.1／LuaJIT 冷读、共享数组、500 条回看、系统值保持、旧槽独有标记、失败迁移及复制删除；已接入集中验收、模块和 Shiori／独立版构建。工作区 `reports/save_structure_20261210.*` 保存真实原版结构与 500 页对照；本轮只更新源码，没有重打安装包。

- `resources/font/`：原生像素与存档回归使用的 `SourceHanSansSC-Regular.otf` 及许可证。2026-12-08 从工作区 `port-restoration/project/resources/font/` 恢复缺失依赖并核对字节；来源与摘要见工作区 `archive/2026-12/20261208_cs2_transition_repair/20261208_font_dependency_restore.json`。
- 2026-12-07 存档／性能审查：`player/core/page_checkpoint.hpp` 和 `majiro_save.lua` 使用按画页／像素位置推进的有界导出，正常多画页存档不再受单次导出 16 MiB 上限阻塞；每条数据命令继续保留原有限制，旧存档的 L／R／B 编码保持可读。`scripts/tests/test_pixel_checkpoint_stream.py` 对 19.7 MB 场景执行桌面／Android 共用实现对拍，并在 Lua 5.1／LuaJIT 中冷启动读档后继续执行，已纳入集中验收和 Shiori 正式构建。
- `VM:function_entry` 统一兼容紧凑函数目录及旧函数行表，供原版存档帧导入和旧帧性能诊断使用；`test_native_frame_resume.py` 覆盖两种 Lua、三种原版存档格式、提交失败回滚及紧凑目录。`test_player_pixel_transactions.py` 补充共享透明蒙版先分配、延迟释放和最后引用回收检查。审查报告位于工作区根 `reports/majiro_performance_review_20261207.md`，调试输出按日期存放于 `archive/`。
- 章节菜单最后一次悬停回调可能在目标画页释放后执行；`$sprite_paste` 按原 EXE 的 live page list 检查拒绝无效目标。`test_player_page_lifetimes.py` 执行原版拒绝路径并与正式 provider 对照，`test_chapter_menu_dispatch.py` 改用真实像素会话验证章节导航。
- 2026-12-07 最终完整离线验收：`run_emulator_audit.py --jobs 6` 的 204/204 套均通过，生产源码与测试在验证期间均未变化；证据归入 `archive/2026-12/20261207_105432_843224_emulator_audit/`。此次未执行真机游戏验证。

- 2026-12-06 回调修复：`player/runtime/majiro_input.lua`、`majiro_syscalls.lua` 使用 VM 的 `function_map` 查询菜单及跨脚本函数，兼容不提供 `functions` 行表的紧凑原生加载器。`scripts/tests/test_compact_area_callbacks.py` 以实际 VM 索引执行两种 Lua 运行时的 106 项回归，覆盖传统菜单、紧凑目录、同名函数首项、零偏移、缺失回调及跨脚本调用，已加入集中验收与 Shiori 构建检查。

- 2026-12-05 后台恢复修复：`player/android/src/org/majiro/player/GameActivity.java`、`GameBridge.java` 通过内部请求唤起重绘，`game_host.cpp` 将该请求与游戏输入隔离。`player/android/gles3_display.hpp` 从 SDL 窗口读取当前 EGLSurface，并在共享上下文退出时同样恢复到新表面，避免最近任务切回后的旧表面引用。配套真机检查已同步至 Shiori 的 `scripts/tools/verify_android_resume.py`；完整原生构建继续使用 `scripts/build/build_android_game.py`。

- `scripts/tests/test_ruri_scene_publication.py`：从合法 start 和公共点击驱动真实剧情 30 次翻页、读档界面，检查 `pic.mjo` 的五次源线程 yield 准备阶段不提前呈现；已纳入集中验收。VM 在同一宿主 slice 内继续有限的不同 yield 位置，重复轮询位置仍等待下一个 tick，多线程轮转和宿主预算继续生效。
- `scripts/tests/test_ruri_transaction_replay.py`、`test_ruri_pipeline_trace.py` 与 `ruri_source_session.py`：从《琉璃交错》原始 start 和公共输入驱动标题/按钮/正文，复现按钮高亮在设置透明度前被宿主预算截断并错误呈现的问题；分别记录真实脚本/图元边界与实际像素轨迹，保护用户游戏和存档。已接入集中验收。
- `scripts/tests/test_transaction_publication.py`、`test_present_delivery.py`：禁用重绘事务的零中途提交、10ms/32ms 有界执行、同 tick 有序回执和失败后禁止成功回执。
- `scripts/tests/test_deferred_followup.py`、`test_texture_scan_followup.py`、`test_render_followup.py`、`test_single_swap_presentation.py`：页/alpha 缓存依赖、局部 GPU 操作、直接 RGBA 比较、CPU 扫描、字形 FBO 合批及 CPU/GPU 单一 Swap 出口；已接入集中验收。`test_mobile_gles_followup.py --serial` 在指定在线设备执行独立原生 GLES 测试，清理远端临时程序。
- `player/android/direct_pointer.hpp` 与 `scripts/tests/test_tablet_direct_input.py`：首触点所有权、触控笔、黑边过滤及合成鼠标去重。独立引擎与 Shiori 的 Overlay 保留各自宿主接口，避免整文件同步覆盖正式性能监控生命周期。
- 本轮同输入前后实测由工作区根 `scripts/analysis/summarize_majiro_render_followup.py` 汇总到 `reports/render_followup_20261203.*`；修改前源码、临时夹具和日志归 `archive/2026-12/20261203_render_followup/`。
- `scripts/tests/test_native_vm.py`、`test_active_thread_scheduling.py`、`test_shiori_runtime_boot.py`：原生热指令双运行时对拍、长期线程调度及正式assets完整启动；`test_gles_integer.py`、`test_video_shared_texture.py`、`test_present_pipeline.py`、`test_render_pipeline_recovery.py` 验证GLES3像素、跨context视频、双线程重叠与失败恢复，已接入集中验收。
- `scripts/tests/test_p0_lua_performance.py`、`test_frame_publication.py`、`test_render_memory_policy.py`、`test_texture_regions.py`：读标与时间片、跨线程帧所有权、字形内存预算和多矩形纹理上传验证，已接入集中验收。历史 A/B 源码可选；新检出也会运行独立正确性验证。
- `archive/2026-12/`：本轮性能优化前置源码、原生参考夹具及日期日志；前后实测索引见工作区根 `reports/performance_optimization_20261203.md`。Shiori 无缓存构建入口为工作区根 `scripts/build/build_shiori_performance.py`，可用 `--reuse-native` 严格复用已核验且输入未变化的原生库。
- `player/`：模拟器核心代码、Lua 运行时与 Android 客户端源码
- `player/android/yield_budget.hpp`：零时长脚本 yield 的宿主事件轮询预算，限制连续立即恢复的次数与墙钟时长。
- `scripts/build/`：构建打包、发布与部署入口
- `scripts/tests/`：集中验收（`run_emulator_audit.py`）调用的回归测试及其共享测试设施
- `scripts/convert/`：Majiro 格式库与资源转换、生成的像素代码
- 针对单款游戏的逆向脚本、设备 campaign 和一次性恢复取证不属于本仓库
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

## 存档空间优化（2026-12-09）

- `player/runtime/majiro_store_gc.lua`（Shiori 位于 `engine-majiro/src/main/assets/runtime/`）按全部存档身份索引验证引用，再分批回收失效块与缩略图。损坏／缺失对象会停止清理；不会清空用户有效槽位。
- Android `SaveChunkIO.java` 在磁盘透明压缩新块并逐批压缩旧有效块，保持 Lua 字节和 SHA-256 内容地址，兼容旧明文块；旧版应用不支持读取新压缩块。
- `storage_format=3` 保留 VM、变量、调用栈与回看状态，图形优先保存经完整页面指纹验证的资源／绘制候选，不再重复保存可重建像素；不一致时保留原像素。旧槽由正常维护 tick 原子重建，验证或发布失败不替换旧槽。
- 已读位置按脚本稀疏位图编码，profile 字段独立成对象；图形命令按页面边界分块，避免定长切分导致整段失效。外部导存档使用 schema 2，并继续读取 schema 1。`test_pixel_checkpoint_stream.py` 同时覆盖新档、旧档迁移、动态像素回退及 Lua 5.1／LuaJIT 冷读。
- 引擎 `scripts/tests/test_save_maintenance.py`、`SaveChunkIOChecks.java` 和 `test_save_upgrade.py` 进入集中验收；Shiori／琉璃直装构建执行相同门禁。调试和验证输出直接归入当月 `archive/`。
