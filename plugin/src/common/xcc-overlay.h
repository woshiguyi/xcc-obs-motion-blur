#pragma once
// 授权提示卡片（画在直播画面上），相处 / 相处 共用。
// 和属性面板顶部的横幅同一套配色和字体：粉紫渐变底、左边徽章、斜体 "产品名"、
// 右边探头的少女。只依赖 Windows（Direct2D + DirectWrite + WIC），不依赖 OBS 和 Qt；
// 插件拿到像素后自己上传成纹理画到画面上。

#include <cstdint>
#include <string>
#include <vector>

namespace xccov {

enum class Theme { Xcc, Lumina };
enum class Tone { Pink, Amber, Ice }; // 粉 = 未激活 / 卡密失效，橙 = 连不上服务器，冰蓝 = 验证中

// 卡片的逻辑尺寸（scale = 1 时）。带阴影时图片四周留 kPad，
// 所以图片大小是 (width + 2*kPad, kCardH + 2*kPad) * scale；不带阴影就是 (width, kCardH) * scale。
constexpr float kCardW = 680.0f;
constexpr float kCardH = 132.0f;
constexpr float kPad = 20.0f;

struct Card {
	Theme theme = Theme::Xcc;
	Tone tone = Tone::Pink;
	std::wstring chip;    // 产品名右边的小标签，例如 "未激活"
	std::wstring title;   // 大字
	std::wstring message; // 说明（foot 为空时最多两行）
	std::wstring foot;    // 最下面一行小字（可以为空）
	std::wstring badgePng; // data/ui/badge@2x.png（可以为空）
	std::wstring girlPng;  // data/ui/girl@2x.png（可以为空；卡片窄于 520 时不画）
	float width = kCardW;  // 逻辑宽度（属性面板里 = 面板宽度）
	bool shadow = true;    // 属性面板里不要阴影
};

struct Image {
	int width = 0, height = 0;
	std::vector<uint8_t> bgra; // 预乘 alpha 的 BGRA，一行 width*4 字节
};

bool Render(const Card &card, float scale, Image &out);

// 铺满画面的粉色水印：一块斜着的 "相处 / 未激活" 小图，插件把它错位平铺在整个画面上。
struct Watermark {
	Theme theme = Theme::Xcc;
	std::wstring line1;    // 大字，例如 "相处"
	std::wstring line2;    // 小字，例如 "未激活 · 相处"
	std::wstring badgePng; // 可以为空
};
constexpr float kTileW = 540.0f; // 一块水印的逻辑尺寸
constexpr float kTileH = 300.0f;
bool RenderWatermark(const Watermark &wm, float scale, Image &out);

} // namespace xccov
