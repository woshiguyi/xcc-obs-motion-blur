// 授权提示卡片：Direct2D 画到 WIC 位图上（CPU 软件渲染，只在状态变化时画一次）。
#include "xcc-overlay.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;

namespace xccov {
namespace {

struct ComScope {
	HRESULT hr;
	ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
	~ComScope()
	{
		if (SUCCEEDED(hr))
			CoUninitialize();
	}
};

D2D1_COLOR_F Hex(uint32_t rgb, float a = 1.0f)
{
	return D2D1::ColorF(rgb, a);
}

D2D1_COLOR_F Rgba(int r, int g, int b, float a)
{
	return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

struct Ctx {
	ID2D1RenderTarget *rt;
	IDWriteFactory *dw;
	IWICImagingFactory *wic;
	ID2D1Factory *d2d;
	D2D1_MATRIX_3X2_F base; // 逻辑坐标 → 像素
};

ComPtr<ID2D1LinearGradientBrush> Linear(Ctx &c, D2D1_POINT_2F a, D2D1_POINT_2F b,
					       std::initializer_list<D2D1_GRADIENT_STOP> stops)
{
	ComPtr<ID2D1GradientStopCollection> coll;
	c.rt->CreateGradientStopCollection(stops.begin(), (UINT32)stops.size(), &coll);
	ComPtr<ID2D1LinearGradientBrush> br;
	c.rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(a, b), coll.Get(), &br);
	return br;
}

ComPtr<ID2D1RadialGradientBrush> Radial(Ctx &c, D2D1_POINT_2F center, float radius, D2D1_COLOR_F inner,
					       D2D1_COLOR_F outer)
{
	const D2D1_GRADIENT_STOP stops[] = {{0, inner}, {1, outer}};
	ComPtr<ID2D1GradientStopCollection> coll;
	c.rt->CreateGradientStopCollection(stops, 2, &coll);
	ComPtr<ID2D1RadialGradientBrush> br;
	c.rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(center, {0, 0}, radius, radius), coll.Get(),
					&br);
	return br;
}

ComPtr<ID2D1SolidColorBrush> Solid(Ctx &c, D2D1_COLOR_F col)
{
	ComPtr<ID2D1SolidColorBrush> br;
	c.rt->CreateSolidColorBrush(col, &br);
	return br;
}

ComPtr<IDWriteTextLayout> Layout(Ctx &c, const std::wstring &s, float px, DWRITE_FONT_WEIGHT weight, float spacing,
				 float maxW, float maxH, bool wrap = false)
{
	ComPtr<IDWriteTextFormat> fmt;
	// Segoe UI + 中文自动回退到微软雅黑（和面板里 Qt 的字体顺序一样）
	if (FAILED(c.dw->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
					  DWRITE_FONT_STRETCH_NORMAL, px, L"zh-cn", &fmt)))
		return nullptr;
	fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
	ComPtr<IDWriteTextLayout> layout;
	if (FAILED(c.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt.Get(), maxW, maxH, &layout)))
		return nullptr;
	// 超出宽度时末尾显示 "…"
	ComPtr<IDWriteInlineObject> ellipsis;
	if (SUCCEEDED(c.dw->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis))) {
		DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
		layout->SetTrimming(&trim, ellipsis.Get());
	}
	if (spacing != 0) {
		ComPtr<IDWriteTextLayout1> l1;
		if (SUCCEEDED(layout.As(&l1)))
			l1->SetCharacterSpacing(0, spacing, 0, {0, (UINT32)s.size()});
	}
	return layout;
}

float Baseline(IDWriteTextLayout *l)
{
	DWRITE_LINE_METRICS m = {};
	UINT32 n = 0;
	l->GetLineMetrics(&m, 1, &n);
	return m.baseline;
}

float Width(IDWriteTextLayout *l)
{
	DWRITE_TEXT_METRICS m = {};
	l->GetMetrics(&m);
	return m.widthIncludingTrailingWhitespace;
}

// PNG → 预乘 BGRA 的 WIC 位图（fade 不为空时按它逐像素乘 alpha）
ComPtr<IWICBitmap> LoadPng(Ctx &c, const std::wstring &path, float (*fade)(float, float))
{
	if (path.empty())
		return nullptr;
	ComPtr<IWICBitmapDecoder> dec;
	if (FAILED(c.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
						    &dec)))
		return nullptr;
	ComPtr<IWICBitmapFrameDecode> frame;
	ComPtr<IWICFormatConverter> conv;
	if (FAILED(dec->GetFrame(0, &frame)) || FAILED(c.wic->CreateFormatConverter(&conv)) ||
	    FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
				    WICBitmapPaletteTypeCustom)))
		return nullptr;
	ComPtr<IWICBitmap> bmp;
	if (FAILED(c.wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &bmp)))
		return nullptr;
	if (fade) {
		UINT w = 0, h = 0;
		bmp->GetSize(&w, &h);
		WICRect all = {0, 0, (INT)w, (INT)h};
		ComPtr<IWICBitmapLock> lock;
		if (SUCCEEDED(bmp->Lock(&all, WICBitmapLockWrite | WICBitmapLockRead, &lock))) {
			UINT stride = 0, size = 0;
			BYTE *px = nullptr;
			lock->GetStride(&stride);
			lock->GetDataPointer(&size, &px);
			for (UINT y = 0; y < h; ++y)
				for (UINT x = 0; x < w; ++x) {
					BYTE *p = px + y * stride + x * 4;
					const float k = fade((x + 0.5f) / w, (y + 0.5f) / h);
					for (int i = 0; i < 4; ++i)
						p[i] = (BYTE)std::lround(p[i] * k);
				}
		}
	}
	return bmp;
}

void DrawPng(Ctx &c, IWICBitmap *src, D2D1_RECT_F dst)
{
	if (!src)
		return;
	ComPtr<ID2D1Bitmap> bmp;
	if (FAILED(c.rt->CreateBitmapFromWicBitmap(src, &bmp)))
		return;
	ComPtr<ID2D1DeviceContext> dc;
	if (SUCCEEDED(c.rt->QueryInterface(IID_PPV_ARGS(&dc))))
		dc->DrawBitmap(bmp.Get(), dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
	else
		c.rt->DrawBitmap(bmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

// 和面板横幅里一样：少女左边 34% 渐入、下面 48% 渐出
float GirlFade(float x, float y)
{
	const float h = std::clamp(x / 0.34f, 0.0f, 1.0f);
	const float v = y <= 0.52f ? 1.0f : std::clamp(1.0f - (y - 0.52f) / 0.44f, 0.0f, 1.0f);
	return h * v;
}

// 四角星（LUMINA 横幅上的闪光）
ComPtr<ID2D1PathGeometry> Sparkle(Ctx &c, D2D1_POINT_2F p, float r)
{
	ComPtr<ID2D1PathGeometry> g;
	c.d2d->CreatePathGeometry(&g);
	ComPtr<ID2D1GeometrySink> s;
	g->Open(&s);
	const float k = r * 0.28f;
	s->BeginFigure({p.x, p.y - r}, D2D1_FIGURE_BEGIN_FILLED);
	const D2D1_POINT_2F pts[] = {{p.x + k, p.y - k}, {p.x + r, p.y}, {p.x + k, p.y + k}, {p.x, p.y + r},
				     {p.x - k, p.y + k}, {p.x - r, p.y}, {p.x - k, p.y - k}};
	s->AddLines(pts, 7);
	s->EndFigure(D2D1_FIGURE_END_CLOSED);
	s->Close();
	return g;
}

void Paint(Ctx &c, const Card &card)
{
	ID2D1RenderTarget *rt = c.rt;
	const bool xcc = card.theme == Theme::Xcc;
	const bool amber = card.tone == Tone::Amber, ice = card.tone == Tone::Ice;
	const float W = card.width, H = kCardH, R = 16, pad = card.shadow ? kPad : 0.0f;
	const D2D1_RECT_F r = {pad, pad, pad + W, pad + H};
	const D2D1_ROUNDED_RECT shape = {r, R, R};

	// 阴影：一层层往外扩的半透明圆角矩形（亮的画面上也看得清边界）
	for (int i = card.shadow ? 10 : 0; i >= 1; --i) {
		const float g = i * 1.6f;
		const D2D1_ROUNDED_RECT s = {{r.left - g, r.top - g + 5, r.right + g, r.bottom + g + 5}, R + g, R + g};
		rt->FillRoundedRectangle(s, Solid(c, Rgba(0, 0, 0, 0.045f)).Get());
	}

	ComPtr<ID2D1RoundedRectangleGeometry> clipGeom;
	c.d2d->CreateRoundedRectangleGeometry(shape, &clipGeom);
	ComPtr<ID2D1Layer> layer;
	rt->CreateLayer(&layer);
	rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clipGeom.Get()), layer.Get());

	// 底色：和横幅一样的斜向渐变
	const float x0 = r.left, y0 = r.top;
	if (xcc) {
		rt->FillRectangle(r, Linear(c, {x0 - 60, y0 - 40}, {r.right + 60, r.bottom + 120},
					    {{0.00f, Hex(0x141a33)}, {0.42f, Hex(0x3a1e4a)}, {0.80f, Hex(0xb8407a)},
					     {1.00f, Hex(0xff86bb)}})
					 .Get());
	} else {
		rt->FillRectangle(r, Linear(c, {x0 - 60, y0 - 40}, {r.right + 60, r.bottom + 120},
					    {{0.00f, Hex(0x2c1226)}, {0.45f, Hex(0x56203f)}, {0.80f, Hex(0xb8407a)},
					     {1.00f, Hex(0xff86bb)}})
					 .Get());
	}
	rt->FillRectangle(r, Radial(c, {r.right, r.top}, W * 0.55f, Rgba(255, 156, 203, 0.85f), Rgba(255, 156, 203, 0))
				     .Get());
	if (xcc) {
		rt->FillRectangle(r, Radial(c, {r.left, r.bottom}, W * 0.42f, Rgba(44, 127, 196, 0.9f), Rgba(44, 127, 196, 0))
					     .Get());
		rt->FillRectangle(r, Radial(c, {x0 + 62, y0 + 64}, 96, Rgba(120, 210, 255, 0.35f), Rgba(120, 210, 255, 0))
					     .Get());
	} else {
		rt->FillRectangle(r, Radial(c, {r.left, r.bottom}, W * 0.45f, Rgba(107, 42, 122, 0.85f), Rgba(107, 42, 122, 0))
					     .Get());
		rt->FillRectangle(r, Radial(c, {x0 + 62, y0 + 62}, 96, Rgba(255, 150, 205, 0.5f), Rgba(255, 150, 205, 0))
					     .Get());
	}
	rt->FillRectangle({r.left, r.top, r.right, r.top + H * 0.46f},
			  Linear(c, {0, r.top}, {0, r.top + H * 0.46f},
				 {{0, Rgba(255, 255, 255, 0.13f)}, {1, Rgba(255, 255, 255, 0)}})
				  .Get());

	// XCC：上下两条带里的速度线（亮头在左，尾巴往右淡出）
	if (xcc) {
		struct Line { float x, y, len, h; bool ice; };
		// 上面两条在标题上方，下面两条贴着底边、在小字右边，都不压字
		const Line lines[] = {{0.30f, 0.06f, 150, 2, false}, {0.58f, 0.10f, 200, 2, true},
				      {0.62f, 0.945f, 170, 2, true}, {0.80f, 0.975f, 110, 2, false}};
		for (const Line &l : lines) {
			const float lx = x0 + W * l.x, ly = y0 + H * l.y;
			auto g = Linear(c, {lx, 0}, {lx + l.len, 0},
					{{0, Rgba(255, 255, 255, 0.7f)},
					 {0.3f, l.ice ? Rgba(120, 210, 255, 0.45f) : Rgba(255, 150, 200, 0.45f)},
					 {1, Rgba(255, 255, 255, 0)}});
			rt->FillRoundedRectangle({{lx, ly, lx + l.len, ly + l.h}, 1, 1}, g.Get());
		}
	}

	// 右边探头的少女（卡片太窄时不画，把地方留给字）
	const bool withGirl = W >= 600 && !card.girlPng.empty();
	if (auto girl = withGirl ? LoadPng(c, card.girlPng, GirlFade) : nullptr) {
		const float gw = 224, gh = 188;
		DrawPng(c, girl.Get(), {r.right - gw + 30, r.top - 2, r.right + 30, r.top - 2 + gh});
	}

	// 左边的竖条：粉 → 冰蓝（LUMINA 是淡紫），连不上服务器时中间是橙色
	const D2D1_COLOR_F mid = amber ? Hex(0xf5a524) : xcc ? Hex(0x7fd8ff) : Hex(0xc9a6ff);
	rt->FillRectangle({r.left, r.top, r.left + 4, r.bottom},
			  Linear(c, {0, r.top}, {0, r.bottom}, {{0, Hex(0xff5fa2)}, {0.5f, mid}, {1, Hex(0xff5fa2)}}).Get());

	// 徽章
	if (auto badge = LoadPng(c, card.badgePng, nullptr))
		DrawPng(c, badge.Get(), {x0 + 10, y0 + (H - 92) / 2, x0 + 10 + 104, y0 + (H - 92) / 2 + 92});

	const float tx = x0 + 10 + 104 + 14;
	const float textRight = withGirl ? r.right - 150 : r.right - 16; // 右边留给少女
	auto white = Solid(c, Hex(0xffffff));

	// 斜体的 "相处"，镀铬渐变
	const std::wstring name = xcc ? L"相处" : L"相处";
	auto nameLayout = Layout(c, name, 22, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 3.4f, 400, 40);
	const float nameBase = y0 + 34;
	float nameW = 0;
	if (nameLayout) {
		const float bl = Baseline(nameLayout.Get());
		nameW = Width(nameLayout.Get());
		rt->SetTransform(D2D1::Matrix3x2F(1, 0, -0.2f, 1, 0, 0) * D2D1::Matrix3x2F::Translation(tx, nameBase) *
				 c.base);
		auto chrome = Linear(c, {0, -19}, {0, 1},
				     {{0.00f, Hex(0xffffff)}, {0.45f, Hex(0xfbeef5)}, {0.56f, Hex(0xe6cdda)},
				      {1.00f, Hex(0xffffff)}});
		rt->DrawTextLayout({0, -bl}, nameLayout.Get(), chrome.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
		rt->SetTransform(c.base);
	}

	// 状态标签：粉色（或橙色）胶囊 + 白点
	float chipRight = tx + nameW;
	if (!card.chip.empty()) {
		auto chipLayout = Layout(c, card.chip, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD, 0.6f, 200, 22);
		if (chipLayout) {
			const float cw = Width(chipLayout.Get()) + 30, ch = 21;
			const float cx = tx + nameW + 10, cy = nameBase - 8 - ch / 2;
			const uint32_t c0 = amber ? 0xf5a524 : ice ? (xcc ? 0x5cc4f2 : 0xb48cf0) : 0xff5fa2;
			const uint32_t c1 = amber ? 0xd9861a : ice ? (xcc ? 0x2f8fd0 : 0x8a62d6) : 0xd9468c;
			auto fill = Linear(c, {cx, 0}, {cx + cw, 0}, {{0, Hex(c0)}, {1, Hex(c1)}});
			rt->FillRoundedRectangle({{cx, cy, cx + cw, cy + ch}, ch / 2, ch / 2}, fill.Get());
			rt->DrawRoundedRectangle({{cx + 0.5f, cy + 0.5f, cx + cw - 0.5f, cy + ch - 0.5f}, ch / 2, ch / 2},
						 Solid(c, Rgba(255, 255, 255, 0.35f)).Get(), 1);
			const D2D1_POINT_2F dot = {cx + 11, cy + ch / 2};
			rt->FillEllipse({dot, 6, 6}, Solid(c, Rgba(255, 255, 255, 0.28f)).Get());
			rt->FillEllipse({dot, 3, 3}, white.Get());
			DWRITE_LINE_METRICS lm = {};
			UINT32 n = 0;
			chipLayout->GetLineMetrics(&lm, 1, &n);
			rt->DrawTextLayout({cx + 19, cy + (ch - lm.height) / 2}, chipLayout.Get(), white.Get());
			chipRight = cx + cw;
		}
	}

	// LUMINA：标签右边三颗闪光（和横幅一样）
	if (!xcc) {
		const float sx = chipRight + 22;
		const float sizes[3] = {5.0f, 3.5f, 5.5f};
		for (int i = 0; i < 3; ++i)
			rt->FillGeometry(Sparkle(c, {sx + i * 28.0f, nameBase - 10 + (i == 1 ? -5.0f : 0.0f)}, sizes[i]).Get(),
					 Solid(c, Rgba(255, 255, 255, 0.9f - i * 0.12f)).Get());
	}

	// 大标题、说明、底部小字
	// 单行的字可以伸进少女左边渐隐的那一段；两行的说明不行（会压到脸）
	const bool twoLines = card.foot.empty();
	const float textW = textRight - tx + (withGirl ? 70.0f : 0.0f);
	const float msgW = textRight - tx + (withGirl && !twoLines ? 70.0f : 0.0f);
	// 放不下就小一号（用不限宽的排版量宽度，限宽的会被省略号截掉）
	auto full = Layout(c, card.title, 22, DWRITE_FONT_WEIGHT_BOLD, 0.5f, 10000, 32);
	const bool fits = !full || Width(full.Get()) <= textW;
	auto t = fits ? Layout(c, card.title, 22, DWRITE_FONT_WEIGHT_BOLD, 0.5f, textW, 32)
		      : Layout(c, card.title, 18, DWRITE_FONT_WEIGHT_BOLD, 0.3f, textW, 32);
	if (t) {
		// 淡淡的投影，让字在粉色背景上更清楚
		DWRITE_LINE_METRICS lm = {};
		UINT32 n = 0;
		t->GetLineMetrics(&lm, 1, &n);
		const float ty = y0 + 46 + (30 - lm.height) / 2;
		rt->DrawTextLayout({tx + 1, ty + 1.5f}, t.Get(), Solid(c, Rgba(40, 10, 30, 0.45f)).Get());
		rt->DrawTextLayout({tx, ty}, t.Get(), white.Get());
	}
	// 没有底部小字时说明最多两行
	const float msgH = twoLines ? 40.0f : 22.0f;
	if (auto m = Layout(c, card.message, 13.5f, DWRITE_FONT_WEIGHT_NORMAL, 0.3f, msgW, msgH, twoLines)) {
		rt->PushAxisAlignedClip({tx - 2, y0 + 80, tx + msgW + 2, y0 + 81 + msgH + 1}, D2D1_ANTIALIAS_MODE_ALIASED);
		rt->DrawTextLayout({tx + 0.5f, y0 + 81 + 1}, m.Get(), Solid(c, Rgba(40, 10, 30, 0.35f)).Get());
		rt->DrawTextLayout({tx, y0 + 81}, m.Get(), Solid(c, Rgba(240, 246, 255, 0.95f)).Get());
		rt->PopAxisAlignedClip();
	}
	if (auto f = Layout(c, card.foot, 11, DWRITE_FONT_WEIGHT_NORMAL, 1.2f, textW, 18))
		rt->DrawTextLayout({tx + 1, y0 + 106}, f.Get(), Solid(c, Rgba(255, 235, 245, 0.7f)).Get());

	rt->PopLayer();
	rt->DrawRoundedRectangle({{r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f}, R, R},
				 Solid(c, Rgba(255, 255, 255, 0.16f)).Get(), 1);
}

// 一块水印：整体斜 -18°，徽章 + 斜体产品名 + 一行小字，粉色半透明
void PaintWatermark(Ctx &c, const Watermark &wm)
{
	ID2D1RenderTarget *rt = c.rt;
	const float cx = kTileW / 2, cy = kTileH / 2;
	const D2D1_MATRIX_3X2_F rot = D2D1::Matrix3x2F::Rotation(-18.0f, {cx, cy}) * c.base;
	rt->SetTransform(rot);

	auto nameL = Layout(c, wm.line1, 40, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 5.0f, 600, 60);
	auto subL = Layout(c, wm.line2, 17, DWRITE_FONT_WEIGHT_SEMI_BOLD, 4.0f, 600, 30);
	if (!nameL || !subL)
		return;
	const float bw = Width(nameL.Get()), sw = Width(subL.Get());
	const float badgeW = wm.badgePng.empty() ? 0.0f : 62.0f, gap = badgeW > 0 ? 12.0f : 0.0f;
	const float blockW = badgeW + gap + std::max(bw, sw);
	const float left = cx - blockW / 2;
	const float tx = left + badgeW + gap;
	const float base = cy + 6; // 大字基线

	if (auto badge = LoadPng(c, wm.badgePng, nullptr)) {
		ComPtr<ID2D1Bitmap> bmp;
		if (SUCCEEDED(rt->CreateBitmapFromWicBitmap(badge.Get(), &bmp)))
			rt->DrawBitmap(bmp.Get(), {left, cy - 30, left + 62, cy - 30 + 55}, 0.5f,
				       D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
	}

	// 大字：斜体（和横幅一样往右斜），粉色半透明 + 很淡的深色描边，亮的画面上也看得见
	const float bl = Baseline(nameL.Get());
	rt->SetTransform(D2D1::Matrix3x2F(1, 0, -0.2f, 1, 0, 0) * D2D1::Matrix3x2F::Translation(tx, base) * rot);
	auto shadow = Solid(c, Rgba(40, 10, 30, 0.16f));
	for (const D2D1_POINT_2F o : {D2D1_POINT_2F{1.5f, 1.5f}, D2D1_POINT_2F{-1, 0}, D2D1_POINT_2F{0, -1}})
		rt->DrawTextLayout({o.x, -bl + o.y}, nameL.Get(), shadow.Get());
	auto pink = Linear(c, {0, -32}, {0, 2},
			   {{0, Rgba(255, 178, 214, 0.62f)}, {0.55f, Rgba(255, 95, 162, 0.58f)}, {1, Rgba(255, 150, 200, 0.62f)}});
	rt->DrawTextLayout({0, -bl}, nameL.Get(), pink.Get());

	// 小字
	rt->SetTransform(rot);
	rt->DrawTextLayout({tx + 3 + 1, base + 10 + 1}, subL.Get(), Solid(c, Rgba(40, 10, 30, 0.14f)).Get());
	rt->DrawTextLayout({tx + 3, base + 10}, subL.Get(), Solid(c, Rgba(255, 214, 234, 0.6f)).Get());
	rt->SetTransform(c.base);
}

template <class F> bool Draw(float logicalW, float logicalH, float scale, Image &out, F paint)
{
	ComScope com;
	const UINT w = (UINT)std::ceil(logicalW * scale);
	const UINT h = (UINT)std::ceil(logicalH * scale);

	ComPtr<IWICImagingFactory> wic;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
		return false;
	ComPtr<IWICBitmap> target;
	if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &target)))
		return false;
	ComPtr<ID2D1Factory> d2d;
	if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())))
		return false;
	ComPtr<IDWriteFactory> dw;
	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
				       reinterpret_cast<IUnknown **>(dw.GetAddressOf()))))
		return false;
	const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
		D2D1_RENDER_TARGET_TYPE_SOFTWARE,
		D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
	ComPtr<ID2D1RenderTarget> rt;
	if (FAILED(d2d->CreateWicBitmapRenderTarget(target.Get(), props, &rt)))
		return false;
	rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
	rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

	Ctx c = {rt.Get(), dw.Get(), wic.Get(), d2d.Get(), D2D1::Matrix3x2F::Scale(scale, scale)};
	rt->BeginDraw();
	rt->Clear(D2D1::ColorF(0, 0, 0, 0));
	rt->SetTransform(c.base);
	paint(c);
	if (FAILED(rt->EndDraw()))
		return false;
	rt.Reset();

	out.width = (int)w;
	out.height = (int)h;
	out.bgra.assign((size_t)w * h * 4, 0);
	return SUCCEEDED(target->CopyPixels(nullptr, w * 4, (UINT)out.bgra.size(), out.bgra.data()));
}

} // namespace

bool Render(const Card &card, float scale, Image &out)
{
	const float pad = card.shadow ? kPad : 0.0f;
	return Draw(card.width + 2 * pad, kCardH + 2 * pad, scale, out, [&](Ctx &c) { Paint(c, card); });
}

bool RenderWatermark(const Watermark &wm, float scale, Image &out)
{
	return Draw(kTileW, kTileH, scale, out, [&](Ctx &c) { PaintWatermark(c, wm); });
}

} // namespace xccov
