#pragma once
// 相处 properties panel, drawn with OBS's own Qt (xcc-ui.cpp).
//
// OBS only lets a plugin put text and native controls into a properties panel.
// The filter adds its status as a rich-text info label ending in a marker
// comment, plus two native buttons. This module (UI thread) finds such labels
// and puts the 相处 header in their place: the animated banner (speed
// lines, the badge dashing with afterimages, italic word mark, the girl), the
// live status card and the two buttons, left-aligned under the card (OBS's own
// two buttons are hidden). It also turns this panel's sliders pink to ice blue.
// If OBS's Qt is not 6.3 or newer, or the header cannot be inserted, the text
// label stays and is refreshed twice a second instead.

#include <cstdint>
#include <string>

struct XccCard {
	int kind = 0; // 0 waiting for a picture, 1 not rendering, 4 running
	double gpu_ms = 0, peak_ms = 0, source_fps = 0, repeats = 0, obs_fps = 0, obs_ms = 0;
	uint32_t lagged = 0;
	std::string meta;
};

// Implemented by the filter (flow-blur-filter.cpp).
bool FlowBlurGetCard(uint64_t id, XccCard &out);
bool FlowBlurStatusHtml(uint64_t id, std::string &out); // text fallback, marker included
void FlowBlurCollectLogs();

std::string StatusUiMarker(uint64_t id);
std::string StatusUiFootMarker(); // footer label: its "使用教程" link is made clickable

void XccUiStart(); // obs_module_load (UI thread)
void XccUiStop();  // obs_module_unload
// true：Qt 面板可用，激活框由面板自己画；false：属性里用 OBS 原生的输入框和按钮激活
bool XccUiActive();

// 授权结果代码（expired、network、format…）对应的中文说明（Qt 面板和纯文字面板共用）
std::string LicenseCodeText(const std::string &code);
