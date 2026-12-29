#pragma once
// 授权失效时铺在画面上的粉色水印（OBS 图形线程用），相处 / 相处 共用。
// 只给插件用（要 OBS 头文件）；Dlss5LiveHost 不包含这个文件。

#include <obs-module.h>
#include <graphics/graphics.h>

#include "xcc-license.h"
#include "xcc-overlay.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace xccov {

inline std::wstring Wide(const char *s)
{
	if (!s || !*s)
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
	std::wstring w(n > 0 ? n - 1 : 0, L'\0');
	if (n > 1)
		MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
	return w;
}

// data 文件夹里的文件 → 完整路径（找不到就是空）
inline std::wstring ModuleFile(const char *rel)
{
	char *p = obs_module_file(rel);
	const std::wstring w = Wide(p);
	bfree(p);
	if (w.empty())
		return w;
	// obs_module_file 给的可能是相对路径（相对 OBS 的 bin\64bit），转成完整路径
	wchar_t full[MAX_PATH * 2];
	const DWORD n = GetFullPathNameW(w.c_str(), (DWORD)(sizeof(full) / sizeof(full[0])), full, nullptr);
	return n > 0 && n < sizeof(full) / sizeof(full[0]) ? std::wstring(full, n) : w;
}

// 每个滤镜一个。Draw / Release 都只能在图形线程里调（render 回调里，或者 obs_enter_graphics 之后）。
class ObsWatermark {
public:
	~ObsWatermark() = default; // 纹理由 Release() 释放（析构时不一定在图形线程）

	// 画面没授权时调用（在 obs_source_skip_video_filter 之后）。cx/cy = 这个源的宽高。
	// 刚启动、第一次验证还没回来时不画，免得每次打开 OBS 都闪一下。
	void Draw(Theme theme, uint32_t cx, uint32_t cy)
	{
		if (!cx || !cy)
			return;
		int kind;
		switch (xcclic::GetStatus().state) {
		case xcclic::State::NoKey: kind = 0; break;
		case xcclic::State::Rejected: kind = 2; break;
		case xcclic::State::Checking: return;
		default: kind = 1; break; // Offline（Active 但已过期也算连不上）
		}
		// 水印大小跟着画面高度走（1080p = 1 倍），按 5% 一档，避免一点点变化就重画
		const float scale = std::clamp(std::round(cy / 1080.0f * 20.0f) / 20.0f, 0.35f, 3.0f);
		const int key = kind * 1000 + (int)std::lround(scale * 100);
		if (key != key_ || !tex_)
			Build(theme, kind, scale, key);
		if (!tex_)
			return;

		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);
		gs_blend_state_push();
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA); // 纹理是预乘 alpha
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), tex_);
		// 错位平铺；每块只画落在 (0,0)-(cx,cy) 里的部分，不会画到这个源外面
		const int stepX = tw_, stepY = std::max(1, (int)(th_ * 0.78f));
		while (gs_effect_loop(effect, "Draw")) {
			for (int row = -1; row * stepY < (int)cy; ++row) {
				const int y = row * stepY;
				for (int x = -tw_ + ((row & 1) ? stepX / 2 : 0); x < (int)cx; x += stepX) {
					const int x0 = std::max(x, 0), y0 = std::max(y, 0);
					const int x1 = std::min(x + tw_, (int)cx), y1 = std::min(y + th_, (int)cy);
					if (x1 <= x0 || y1 <= y0)
						continue;
					gs_matrix_push();
					gs_matrix_translate3f((float)x0, (float)y0, 0.0f);
					gs_draw_sprite_subregion(tex_, 0, (uint32_t)(x0 - x), (uint32_t)(y0 - y), (uint32_t)(x1 - x0),
								 (uint32_t)(y1 - y0));
					gs_matrix_pop();
				}
			}
		}
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(srgb);
	}

	void Release()
	{
		if (tex_)
			gs_texture_destroy(tex_);
		tex_ = nullptr;
		key_ = -1;
	}

private:
	void Build(Theme theme, int kind, float scale, int key)
	{
		Release();
		key_ = key; // 画失败也记下，免得每帧重试
		static const char *const kLine2[] = {"License.WmNoKey", "License.WmOffline", "License.WmRejected"};
		Watermark wm;
		wm.theme = theme;
		wm.line1 = theme == Theme::Xcc ? L"相处" : L"相处";
		wm.line2 = Wide(obs_module_text(kLine2[kind]));
		wm.badgePng = ModuleFile("ui/badge@2x.png");
		Image img;
		if (!RenderWatermark(wm, scale, img) || img.width <= 0 || img.height <= 0)
			return;
		const uint8_t *data = img.bgra.data();
		tex_ = gs_texture_create((uint32_t)img.width, (uint32_t)img.height, GS_BGRA, 1, &data, 0);
		tw_ = img.width;
		th_ = img.height;
	}

	gs_texture_t *tex_ = nullptr;
	int key_ = -1;
	int tw_ = 0, th_ = 0;
};

} // namespace xccov
