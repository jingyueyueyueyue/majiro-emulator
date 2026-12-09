# 独立 Majiro Android 模拟器

本目录属于独立模拟器项目。最终平台为 Android ARM64，Windows 仅用作原版对照和格式／像素调试。旧 Artemis 移植位于项目根的 `runtime/`、`projects/windows/` 与 `resources/native/`，本模拟器不会加载或打包其运行时代码。

目录：

- `core/`：C++20 ARC/MJO、图像、存档格式及平台无关像素接口。
- `runtime/`：独立 Lua Majiro VM、系统调用及按原 EXE 实现特征选择的行为；不依赖游戏名或 EXE 指纹白名单。
- `native/`：独立像素算法源码；Windows I/O 只用于本项目的分析探针，Android 由适配生成器取出平台无关算法。
- `tables/`：本项目固定的指令表与已知调用名称。分析结果可以与旧移植共用，运行时文件不自动同步。
- `android/`：SDL、JNI、SAF、触摸、媒体和生命周期宿主；`yield_budget.hpp` 对零时长脚本 yield 限制为连续最多 4 次且小于 2 ms，达到预算后至少等待 1 ms。

构建入口仍按用途放在根 `scripts/build/`：`build_player_core.py`、`build_android_game.py`、`build_android_probe.py`。`build_player_native.py` 只生成 `resources/player/native/` 内的独立 Windows 对照 DLL。`build_native.py` 及 `build_windows.py` 属于旧移植，独立模拟器构建不会调用它们。

资源从用户选择的游戏目录按需读取；游戏 ARC、EXE 和汉化资料可作为共同只读研究输入。实际存档、缓存和程序状态按模拟器自己的游戏身份隔离。APK 内部使用 `runtime/` 逻辑路径，但打包来源必须是本目录的 `runtime/`。

原 PC FONTCHANGER 替字汉化可直接采用根目录的 ARC、hook.ini 和配套 TTF，在自动／本地汉化模式读取；不需要重新生成中文 MJO 或运行 Windows DLL。首个支持的配置为 `LOADDLL=FONTCHANGER.dll`、`CHARSET=128`、`A/IA/W=1`、`IW=0`、宽高比例 100，字重从 WEIGHT 读取。已有 patches/manifest.json 优先，其他字符集／模式不自动猜测。原字节身份在 VM 和保存时保留，绘制前才恢复字体码位；字体与配置摘要绑定文本身份。`scripts/analysis/test_pc_font_patch.py` 使用 SUMIRE／煌乙女转换前输入，纳入集中验收及 Shiori 正式构建门禁。2026-12-09 仅交付源码与离线验证，未构建安装包。

加载 ARC 时，自动将游戏根目录与声明的本地补丁目录作文件大小及逐字节比较，重复的本地补丁不再作为原版资源加载。日语、在线与本地汉化模式共享此分层规则；不同内容的更新包正常保留。不使用游戏指纹、游戏白名单或认证，也不改写用户资源。回归入口为 `scripts/analysis/test_archive_layers.py`，已纳入主测试流程。

统一构建与回归入口为 `python -B -X utf8 scripts/build/run_emulator_audit.py --build --package`。它先构建同源核心与像素提供器，运行原 EXE 差分、正式 Java/Lua 配置、存档故障注入和宿主契约检查，通过后打包。`--suite` 可只复查指定测试；按上次耗时优先调度长测试，报告同时绑定生产源码与测试源码。

本工作树的 PSP 存储扩展 `$psp_storage_commit`／`$psp_storage_receipt`／`$psp_storage_capacity` 的数字hash分别为1253672187／3516215086／1862927677。commit返回新generation，仅实际同步store.flush成功且dirty已清才记录status1；失败记录status-1与error，旧generation拒绝。capacity返回目标存档目录的真实可用字节ASCII，不能替代原PSP mode8的簇数或所需空间字符串。Android写档先同步文件，再rename并同步父目录，任一失败都不会发成功回执。真实本地磁盘读回、失败及重试检查为 `scripts/analysis/test_psp_storage_receipts.py`。

存档适配另使用 `$psp_storage_manual`（347477138）、`$psp_storage_begin`（3423196819）、`$psp_storage_abort`（1278867362）。manual无参开启会话显式提交，定时和退出flush仅保留dirty，不提前发布或后台重试；非PSP会话保持原行为。begin接受三个int32持久键，深拷贝该profile的buffer／version／length后允许标准MJO写入；commit失败或显式abort只将这三个键恢复为store最近成功发布索引中的值，不覆盖其它设置、进度或原工作缓冲。同VM失败保存／删除后的load因此与冷启动一致；新的显式请求仍能重试。若索引已发布而后续旧对象清理失败，仍返回实际错误，并以真实新索引为准，不能假装磁盘已回滚。

mode8 使用明确的 `target-profile-upper-bound-v1` 目标分配策略。`$psp_storage_sizes`（1230063）接受bufferhash、versionhash、lengthhash、原字节数、schema五个整数，返回请求generation；`$psp_storage_sizes_receipt`（191723773）接受generation、field。field0为status，1原兼容结果，2所需簇数，3可用簇数（uint32位模式），4所需空间八字节rawhex，5实际error，6policy名称，7目标allocation unit字节数，8／9／10为所需分配／序列化文件／实际probe分配字节ASCII。已完成回执以外不可读取数据字段，旧generation拒绝。

规划复用生产profile／store编码器，将原74296字节数组每个字节用255界定最大编码长度，保留实际当前设置／进度和slots元数据。计划包含真实56000字节对象块、原子索引描述符及一个目录分配单位，不抵扣已有去重对象。它不改原缓冲、已有index或正式存档文件。Android `PspStorageCapacity` 使用保存目录的实际StatFs blockSize／availableBlocks，在该游戏目录内唯一命名的probe目录写非稀疏随机数据，逐文件sync、目录fsync和stat.st_blocks检查分配，再在finally清理并sync父目录；任何写入、同步、分配或清理错误都不能完成查询。空间不足只使用实际geometry／ENOSPC回执，不捏造可用簇。

所需空间文字依据“所需簇数×目标分配单位”，使用已固定公开PPSSPP `GetSpaceText(roundUp=true)` 的兼容策略，补齐为原八字节字段；可用空间从不用于这段文字。此策略不是已证明的PSP固件usedSpace32通式，也不表示目标Majiro对象与原SECURE.BIN／SFO／icon文件有相同大小。原版资源继续保存在原资源库。实际缺档返回原SIZES_NO_DATA801103C7并交给原703DC无符号簇比较；实际已提交profile存在时返回0。独立真实磁盘allocation／commit／冷读和错误回归在 `test_psp_storage_receipts.py`；生产Java验证、finally清理、ENOSPC、同步失败及真实Android API编译在 `test_psp_capacity.py`，其JVM geometry为明确fixture，不能当作设备已执行。

PSP 对话框扩展 `$psp_dialog_submit`／`$psp_dialog_receipt` 的数字hash为4152814362／1105651789。submit(rawhex,options)保留原UTF-8字节并使用独立generation，支持原0x90／0x190的Yes／No和0xA0的OK；默认No映射至真实负按钮焦点。receipt(generation,field)的field0实际poll状态0等待／1完成／-1错误，field1为已实际回复的PSP结果1／2，field2错误，field3原rawhex；旧generation返回-2。UI提交成功仍是等待，不能直接确认。传输直接使用HOST.dialog，绕过游戏CP932或译文显示转换；Android系统UI外观不冒充PSP系统UI素材。`test_psp_dialog_receipts.py`的回复是明确边界fixture，`test_android_dialogs.py`验证实际Java请求所有权，均不等于用户在设备上已确认。

本工作树另提供 PSP 影片证据与显示所有权扩展。Lua 注册位于 `runtime/majiro_psp_movie.lua`、`runtime/majiro_psp_display.lua`，经 `HOST.psp_movie`／`HOST.psp_display`、`android/psp_movie.hpp`／`android/psp_display.hpp` 连接真实 Java 解码器与 SDL 渲染器。这些数字 hash 属于明确的目标宿主扩展；MJO 文件和指令仍使用标准格式。

影片扩展的调用约定如下。generation、token、page 为正整数；未提供新帧时 acquire 返回 0。失效代次、重复释放、无效字段或宿主错误会终止该调用。

| 数字 hash | 调用 | 返回与约束 |
| --- | --- | --- |
| 2503790053 | generation() | 当前或最近启动的实际解码器代次；尚无播放时为 0。 |
| 3996881080 | receipt(generation, field) | field 0–9 依次为 generation、ready、eof、stop_requested、released、failed、sequence、width、height、leases；field 10 为实际错误字符串。 |
| 4257726 | stop(generation) | 向匹配的实际解码器请求停止，成功接收返回 0；接受请求不表示资源已经释放。 |
| 2095785211 | acquire(generation, after_sequence) | 取得序号严格更新的不可变解码帧，返回独立 token，并在实际像素提供器建立独立页面。 |
| 3147473438 | frame(token, field) | field 0–4 依次为该租约的 generation、sequence、page、width、height。后续解码不会改写已取得的帧。 |
| 602220000 | release(generation, token) | 释放实际页面和相同代次的 Java 租约，成功返回 0。 |
| 2828391421 | forget(generation) | 仅在实际 released 且没有剩余租约后删除回执，成功返回 0。 |

`MovieReceipts` 的 ready、eof、released 与错误来自实际解码／GL 及清理路径，回执独立于标准媒体层的本地 movie slot。`$movie_stop` 保留原有清空本地 slot 的行为；应用 2 必须继续检查同代次的实际 released、failed 和 leases，不能将后续 `$movie_stat=0`、已接受的 stop、影片时长或本地计时作为终止确认。自然 EOF 与主动 stop 分别记录；关闭超时或清理错误保留为失败。已取得的帧在后端关闭后仍由租约持有，释放后才能 forget。

显示扩展通过 Android `Choreographer.FrameCallback` 记录实际回调，接口如下。

| 数字 hash | 调用 | 返回与约束 |
| --- | --- | --- |
| 1557916375 | capture() | 原子锁存当前显示样本，返回 ready 0／1。轮询本身不增加计数。 |
| 3348183648 | field(index) | 读取上次 capture：index 0–4 为 ready、vcount、clock_low、clock_high、epoch。必须先 capture。 |
| 1392810308 | owner(0／1) | 显式释放／取得显示所有权，原生接受后才同步 Lua 的 `state.psp_display_owner`，成功返回 0。 |
| 714727973 | present(page) | 使用实际像素页面同步调用 `SDL_RenderPresent`，只有成功提交新的一次呈现才返回相同 page。页面缺失、暂停、无 renderer 或任一渲染失败均不返回成功回执。 |

vcount 是 Android 实际显示回调计数，按 32 位自然回绕；clock 为真实 `frameTimeNanos / 1000` 的 64 位微秒值，通过两个有符号 32 位字传递。它没有校准为 PSP 的垂直同步频率或原计时器频率。暂停／恢复切换 epoch 并清除 ready 与时间戳；暂停间隔不补造回调，旧回调及延迟的旧恢复任务不能重新激活时钟。重复或倒退的时间戳不产生新计数。SDL 呈现回执证明提交成功，实际屏幕扫描、GPU fence 与 PSP VBlank 仍需独立验证。

应用 2 在影片启动前取得 owner，按原输入策略显式请求停止。每个新播放代次在 owner 存在时向媒体提供器传入 `skippable=false`；普通 Majiro 播放保持 `true`，后续 owner 切换不会改写已经提交的播放请求。拥有显示期间，宿主禁止旧影片自动覆盖与普通外层 `Presentation.draw`，由应用顺序取得帧、复制到 draw 页面、释放租约，再实际 present。退出时完成解码器清理和外层最终画面的呈现后才释放 owner，并清除旧影片覆盖缓存。`PLAYER_TICK → system.poll → media.update_pending` 当前没有按输入自动停止影片的路径。

PSP 水仙工作区的主流程已接入 `scripts/analysis/analyze_psp_target_movie_bridge.py`、`verify_psp_movie_input_ownership.py` 与 `analyze_psp_target_display.py`。显示验证支持 `--target`、`--reference`、`--stage all|java|cpp|mjo`，默认 all；完整命令为 `python -B -X utf8 scripts/analysis/analyze_psp_target_display.py --target <psp-platform-checkout> --reference <reference-checkout> --stage all`。完整报告与编译、失败注入证据归档到该工作区的 `archive/2026-12/20261201_target_display_analysis.json` 和 `20261201_target_display_evidence.zip`；单阶段文件增加 `_java`／`_cpp`／`_mjo` 后缀。Java 与真实 Android ARM64 宿主编译、受控 SDL 失败注入和标准 MJO 执行各有明确范围，不代表已在设备上验证影片声音、画面、时序或完整游戏。

PSP 控制器通过显式宿主扩展 `0xA4C9C1EA`（ASCII `psp_controller_sample` 的 CRC32）读取；它不是原生 Majiro 系统调用，游戏文件仍使用标准 MJO 指令。调用形式为一个整数参数：先调用字段 `0`，将最新的一次完整原生采样锁存并返回序号；再以字段 `1`、`2`、`3`、`4`、`5` 分别读取 PSP active-high `Buttons`、模拟摇杆 X、模拟摇杆 Y、轮询返回值、来源标志。这些字段在下一次字段 `0` 调用前保持同一快照，独立于 `$kb_read` 的边沿消耗以及鼠标／键盘开关。序号按原生 uint32 递增，返回 MJO 时使用相同位模式的 signed32；摇杆范围为 0..255，中立为 128。

宿主在每个未暂停 SDL 帧的 `PLAYER_TICK` 前进行一次实际采样。轮询成功返回 `1`，枚举／打开失败和缺失采样返回 `-1`，失败时按键和摇杆回到中立。失焦返回成功的中立采样，并清空实体／触屏持有者；重新聚焦后的系统重复 DOWN 无法恢复已经释放的键，须重新按下。来源标志位 0 表示 SDL 实体键／触屏路径，位 1 表示已打开的 SDL 手柄，位 8 表示前台焦点。所有已连接手柄按键取并集，最低 SDL joystick instance ID 的左摇杆提供 X/Y；宿主不增加 PSP 连发或死区，保留原控制器脚本的处理。

键盘与真实触屏 DOWN/UP 映射为：Backspace=SELECT，Tab=START，方向键=十字键，Q=L，W=R，S=△，A=□，Z／Enter=○，X／Escape／Space=×。触屏面板提供独立 L/R、四个面键、START/SELECT，并允许 L+方向键等同时持有。旧 `GameTouchKeys` 八键队列仍只提供一次性 PC 边沿，不作为 PSP 按住来源。`scripts/analysis/test_psp_controller.py` 验证生产 SDL 事件块、手柄提供器、C++ 控制器与 Lua 锁存；传入 `--sdk` 可额外编译真实 Android ARM64 宿主语法。`test_android_touch_keys.py` 验证真实 Activity／触屏处理器，支持显式 `--java`、`--sdk`、`--sdl-jar` 读取已有工具链。

音频存档保留解析后的资源名，读档及音乐出栈时从当前游戏资源重新取得缓存路径；旧存档使用原有 `name`／`loop_name` 兼容恢复。宿主缓存命中前核对文件存在性、长度与 SHA-256，音频和私有字体共用内容校验及原子发布。`scripts/analysis/test_media_cache_recovery.py` 已纳入统一验收，覆盖全部音频通道、普通／外部读档、旧存档、循环段、暂停、压栈、替换和失败回滚；Java／C++ 文件检查直接使用生产缓存实现。

快速盘点运行 `scripts/analysis/inventory_player_entries.py`，结果见根 `reports/player_entry_progress.json/.md`；注册覆盖和桌面差分通过均不能替代 Android 实机全路线验收。游戏素材、译文、签名密钥、个人配置、生成的 `patches/` 数据与测试归档均保留在本地。

存档审修入口已归入统一验收：`test_save_versions` 直接执行历史 Git／APK 中的写档代码，验证三个文字模式、本地／外部存档、升级身份迁移、嵌套调用、共享数组及旧音频路径恢复；`test_historical_gameplay_saves` 对恢复包的五个真实槽核对原脚本哈希、实际渲染并继续正文，再保存和读取。原版格式专项覆盖 V1.102／V1.103／V1.104／V1.105，并从全部 17 个原 EXE 盘点格式签名；`test_native_frame_resume` 使用原 EXE 写入器，`test_native_story_resume` 使用真实 V1.104 四层帧存档及配套系统／已读文件。原版导入仍要求明确的脚本版本身份绑定，系统内的旧资源指针还需绑定原脚本的赋值位置与当前重建资源，场景通过原游戏 `HOT_RESET` 重建并在图形事务内完成，失败恢复原场景。

`test_native_string_bytes` 验证全部单字节和双字节输入的无损往返。原版系统存档中的混合编码及重复 CP932 映射使用私用字符保存原始字节，哈希、比较与后续保存仍使用同一字节序列。

影片纹理和原版场景重建后的存档冻结实际页面、调色板、遮罩关联及释放状态，避免重新播放可变影片源导致像素变化。共享页面快照编码在 `core/page_checkpoint.hpp`，Windows／Android 使用同一实现。测试、构建和失败注入证据直接写入日期归档，正式游戏与玩家存档保持原字节。

有设备连接时，运行 `python -B -X utf8 scripts/analysis/test_android_library_batch.py --repeats 1 --mode current --mode original` 检查整库启动。该入口先比对安装包哈希，分别检查保留的用户偏好与原文模式，记录实际 VM 等待、SDL 呈现、非空画面、截图和启动错误。检查结果、执行范围和设备状态记录在本地验收报告。

文本资源现按原文、本地、在线模式选择来源和编码。自动模式只有在声明资源齐全且启动前校验通过后才启用本地层；缺失、冲突或编码未声明时停止，避免静默混层。本地图片 ARC 即使同时列在普通 ARC 中，也只能提供图像。原文和在线共用原始脚本，在线译文只用于显示。

已有“本地汉化”偏好在游戏未声明文本补丁时使用原文，图像或字体单独存在不算文本汉化；声明了不完整或冲突的文本补丁仍会报错。启动校验通过原生字节通道计算 SHA-256，二进制字符表不经过 Java 字符串转换。

现有 schema 1 的原 MJO＋顺序 TXT 适配和 pinned raw/tunnel 补丁继续使用原哈希及锚点，不更改译文。schema 2 增加 `encoded_text`、`archive_encodings`、`resource_hashes`、`metadata_hashes`、`vm_encoding`，明确 CP932、CP936 或 UTF-8；`shared_image_archives` 可明确选择原文／在线共用的图像层。补丁 Lua 仅作为受限字面量表解析，不执行代码。

schema 1 的 `image_archives` 保持原有跨模式图像可见性，保证原始标题与菜单所需的图像仍可读取；归档中的 MJO、CFG、ENV、TXT 始终不通过图像作用范围加载。schema 2 默认只在本地模式加载图像，跨模式共享必须列入 `shared_image_archives`。

启动时校验有效脚本与配置，并建立最多 16 MiB 的会话字节快照；未缓存资源读取时必须匹配初始内容和来源。下一次启动重新校验，图像／音频不做全文身份哈希。文本身份包含有效文本、来源、适配器字节和 VM 编码；旧存档索引保留并分区，脚本输出按新身份隔离。专项入口为 `scripts/analysis/test_text_resources.py`，旧五个文本测试名称仍保留，统一审修内共享一次同源 Java／C++／Lua 验证。
