# Majiro 模拟器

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
