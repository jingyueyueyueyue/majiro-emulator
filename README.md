# Majiro 模拟器

在 Android 手机和平板上运行 Majiro 视觉小说。选择自备的游戏目录即可开始，支持本地汉化、在线翻译、触屏操作和兼容的 PC 存档。适用于 ARM64 设备。

[独立版下载](https://github.com/jingyueyueyueyue/majiro-emulator/releases) · [Shiori 三引擎启动器](https://github.com/jingyueyueyueyue/Shiori) · [运行时接口](player/README.md)

## 游玩与兼容

- 支持直接触摸、虚拟鼠标、外接键盘和触屏快捷键，按原比例显示或全屏拉伸。
- 支持剧情回看、语音重播、多槽存读档、自动播放和快进。具体功能取决于原版脚本。
- 文本模式包括自动、原文、本地汉化和在线翻译。可导入个人字体，常见 FONTCHANGER 补丁可直接使用游戏目录中的 `hook.ini`、TTF 和 ARC。
- 支持 Majiro V1、V2、V3 封包。原版存档导入会校验脚本版本和资源身份。切换语种或补丁前请留意各自的存档分区。
- 支持作为 TyranorNext 的第三方运行时模块启动，包名为 `com.tyranor.runtime.majiro`。

## Shiori 1.6.0 中的读档改进

读取《琉璃交错》等作品的存档时，先检查数据是否完整、脚本版本是否匹配。遇到可恢复的错误，会保留原存档并提示玩家尝试其他槽位。恢复画面前会释放用完的临时数据，降低读档时的内存占用。

## 致谢

感谢 [LuaJIT](https://github.com/LuaJIT/LuaJIT)、[Lua](https://github.com/lua/lua) 和 [SDL](https://github.com/libsdl-org/SDL) 为脚本执行、画面和输入提供支持。[ijkplayer](https://github.com/bilibili/ijkplayer) 提供 Java 接口，ARM64 媒体库取自 [Tyranor-Next](https://github.com/SIRENA-Core/Tyranor-Next/tree/42c4fc80ee3d8b94e1a1e60752a882371698ef43/engine/src/main/jniLibs/arm64-v8a)。感谢 [FFmpeg](https://github.com/FFmpeg/FFmpeg)、[vgmstream](https://github.com/vgmstream/vgmstream) 和 [mpg123](https://www.mpg123.de/) 的音视频支持，也感谢 [majiro-py](https://github.com/trigger-segfault/majiro-py) 整理的指令和标志资料。

## 当前源码 · 2026-12-22

独立版发布标签为 `v0.5.1`。当前源码支持 `storage_format=4`，由系统档维护系统变量、注册表和已读标记。旧格式逐槽迁移，保存保留剧情恢复所需的回看和动态像素。系统档在稳定等待边界按变化增量提交，显式保存、切后台和正常退出时及时写盘。

方向键松开后停止菜单重复切换，Page Up、Page Down、中键和按键释放等待按原版语义处理。图形管线复用驻留纹理，延迟导出存档点像素，读取旧档时重建紧凑脚本的位置索引。

进度模块分别跟踪保存点与系统档的已读变化。系统档按 VM 实际等待结果和单调时钟安排写入，复用已发布且未变的槽位目录。画面恢复时先用保留的场景重建首帧，新上下文交换成功后恢复先前的渲染选择。影片纹理与着色器缓存按 EGL 共享组代际隔离。

### Shiori 1.5.9 中的 Majiro 修复

- 《琉璃交错》的选章脚本通过 `$exec` 切换剧情时，局部变量随调用栈消失，底图及其蒙版仍占用约 7.03 MiB。切换脚本和读档时会检查这四种选章底图的引用，回收闲置页面，保留活跃线程、精灵及其他页面仍在使用的资源。
- `$pic_unpack` 的临时源图直接使用 RGBA 透明度，减少一张临时蒙版。图像页总预算维持 256 MiB。

### Shiori 1.5.8 中的 Majiro 优化

- 绘字时复用整行的字形字符串和画笔，透明度蒙版按每像素 1 字节传输，减少 Java 和原生层之间的数据复制。
- CPU 合成帧在尺寸和偏移匹配时直接交给呈现端。影片纹理按帧复用，减少重复上传和画面交换。
- 存档分块改用字节数组传输，已压缩的数据在校验后直接复用。系统进度提交时减少对未变化槽位的重复编码和散列计算。
- 性能浮窗增加渲染后端、图像缓存、逻辑和交换耗时，分别列出提交帧率与屏幕刷新率。

## 目录说明

| 目录 | 职责 |
| --- | --- |
| `player/core/`、`player/native/` | ARC、MJO、存档、画页与像素算法 |
| `player/runtime/`、`player/tables/` | 独立播放器 Lua 运行时、指令表和宿主扩展 |
| `player/runtime/majiro_pc_save.lua`、`majiro_pc_writer.lua` | 可选的 PC 存档目录适配、原版剧情槽、系统档、CG 与已读记录 |
| `player/android/` | Android 客户端、SDL、JNI、渲染与媒体 |
| `runtime/` | 旧移植运行时和兼容性对照 |
| `config/`、`localization/` | 引擎配置、依赖清单和播放器界面文本 |
| `references/` | 固定版本依赖及许可证 |
| `scripts/build/`、`scripts/convert/`、`scripts/tests/` | 构建、格式处理、集中验收和回归夹具 |

## 构建与验收

在仓库根目录运行。完整验收需要 Windows 原生工具链、Android SDK/NDK、媒体依赖、测试字体以及本地样本。可用 `--help` 查看可单独执行的 `--suite`。

```powershell
python -B -X utf8 scripts/build/run_emulator_audit.py --help
python -B -X utf8 scripts/build/run_emulator_audit.py --build --package --package-main
```

`--build` 构建桌面核心、像素库和 Android 宿主。`--package` 在验收成功后生成恢复包，加上 `--package-main` 生成正式模块。PSP 控制器、对话框、影片和持久化接口见[播放器说明](player/README.md)。

支持存档目录协议的宿主可选择 PC 的 `savedata` 或 `save`。Shiori 使用原版脚本帧、栈布局和场景恢复回调读取 `majiro_NNNN.sav`，按 EXE 签名写回 V1.102–V1.105 普通槽。保留模拟器自己的完整检查点。跨平台续读要求资源与脚本版本匹配。测试入口为 `scripts/tests/test_native_frame_resume.py` 和 `scripts/tests/test_native_story_resume.py`。

本地汉化清单支持 UTF-8 BOM。编码字段会把 `GBK` 归一到 `cp936`、`UTF8` 归一到 `utf-8`，并识别 `windows-31j` 和 `ms932`。FONTCHANGER 另支持带字节序标记的 UTF-16 `hook.ini` 与带双引号的字体路径。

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
