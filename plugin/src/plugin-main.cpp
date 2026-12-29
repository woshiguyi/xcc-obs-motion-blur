// Modified 2026-12-30 by 相处 (XCC): rebranded from SL VELOX open-source edition
// (GPL-2.0-or-later, original copyright retained in LICENSE / 修改说明.md).
#include <obs-module.h>

#include "xcc-license.h"
#include "xcc-ui.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("xcc-obs-motion-blur", "en-US")

void flow_blur_register_filter();

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Xiangchu OBS real-time optical-flow motion blur filter (open source, GPL)";
}

bool obs_module_load(void)
{
	// 开源版：不需要卡密，不联网（见 xcc-license-open.cpp）
	xcclic::Start(xcclic::Config{});

	flow_blur_register_filter();
	blog(LOG_INFO, "[xcc-motion-blur] 相处OBS实时动态模糊 %s (open source) loaded (built against libobs %d.%d)",
	     PLUGIN_VERSION_STRING, LIBOBS_API_MAJOR_VER, LIBOBS_API_MINOR_VER);
	XccUiStart();
	return true;
}

void obs_module_unload(void)
{
	XccUiStop();
	xcclic::Stop();
}
