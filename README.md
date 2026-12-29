# 相处OBS实时动态模糊

OBS Studio 光流动态模糊滤镜：用光流算出画面里每个像素的运动方向，
沿运动方向拖出运动模糊，适合游戏直播、录屏。零延迟（只用当前帧和上一帧），
静止的 HUD、小地图、准星尽量保持清晰。

**开源免费：不需要激活、不需要联网。**

本项目基于开源项目 SL VELOX 开源版（原作者少萝电竞）改名修改，
按 GPL-2.0-or-later 发布，见 `LICENSE` 与 `修改说明.md`。功能与原开源版一致。

## 安装

1. 先关闭 OBS，双击 `相处OBS实时动态模糊-Setup.exe`：自动找到 OBS
   （安装版、Steam 版都行），检查显卡和 DirectX，装完逐个校验文件。
   - 少数 Windows 10 缺 WebView2 时会提示，按提示装好再运行。
   - 弹出安全警告时，点「更多信息 → 仍要运行」。
2. 同包还有 `环境检测.bat`、`收集日志.bat`、`卸载.bat`。

## 使用

1. 打开 OBS，在游戏采集源上点右键 → **滤镜**。
2. 效果滤镜点「+」，选 **相处 光流动态模糊**，加上就直接生效。
3. 设置页顶部是实时状态卡：运行中、滤镜 GPU 耗时、源帧率、OBS 渲染、
   GPU 峰值；下面是「刷新状态」「收集日志（保存到桌面）」按钮和参数区。

| 参数 | 说明 |
|---|---|
| 模糊强度 | 1.0 = 拖尾等于一帧内的移动距离；默认 2.0 |
| 运动灵敏度 | 越高越细微的运动也会被拖出模糊，但更容易有果冻感；默认 100 |
| 最大模糊长度 | 单个像素最长拖多少像素，防止快速甩枪时整个画面糊掉 |
| 运动阈值 | 每帧移动小于这个距离的地方不模糊 |
| 最大采样数 | 拖尾上最多取多少个点，越高越平滑，也越吃显卡 |
| 边缘保护 | 防止静止的 HUD、小地图被周围运动的画面拖进来 |
| 时间平滑 | 混入上一帧的运动方向，减少果冻感 |
| 分析精度 | 完整 / 高 1/2 / 中 1/4 / 低 1/8；显卡较弱时选「高」或「中」 |
| 显示运动向量 | 调试用：颜色 = 方向，亮度 = 速度 |

**电脑要求**：Windows 10/11 64 位，OBS 28 或更新，支持 DirectX 11 的显卡
（推荐 NVIDIA 独显；老核显能跑但很慢）。

## 从源码编译

### GitHub Actions（推荐）

把本仓库推到 GitHub 后，在 Actions 页手动运行 **build** workflow
（或推送到 main 自动触发）：windows-latest 上自动下载 OBS 28.0.0 源码、
OBS 28.0 官方 zip（取 obs.dll 生成导入库）、obs-deps Qt6 2022-08-02、
WebView2 NuGet 1.0.4314.35，运行 `tools/build.ps1 -Zip`，
安装包 zip 作为 artifact 上传。

### 本地 Windows

需要 Visual Studio 2022（C++ 桌面开发）、CMake 3.24+、OBS 28.0.0 源码
（libobs 头文件）、OBS 28.0 的 `obs.dll`、obs-deps Qt6 2022-08-02、
NuGet 包 Microsoft.Web.WebView2 1.0.4314.35，然后：

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -ObsDll "<OBS 28>\bin\64bit\obs.dll" -ObsSourceDir "<obs-studio-28.0.0>" -Qt6DepsDir "<obs-deps-qt6>" -WebView2Dir "<webview2 包目录>" -Zip
```

结果在 `portable\相处OBS实时动态模糊-<version>-开源版\`。

## 许可证

GPL-2.0-or-later。原作者版权声明与修改记录见 `LICENSE`、`修改说明.md`。
