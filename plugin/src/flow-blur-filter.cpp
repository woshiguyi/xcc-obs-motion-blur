// Optical-flow motion blur filter.
//
// Per video frame (once, however many views draw the source):
//   1. render the filter's input into `input` (full resolution, RGBA)
//   2. build a luma pyramid of it (base level = 1/2, 1/4 or 1/8 of the input,
//      then halves down to ~8 px)
//   3. block-match the pyramid against last frame's pyramid, coarse to fine,
//      with a 3x3 vector median after every level -> flow in full-res pixels.
//      Candidates: no motion (with a head start on the base level), the
//      coarser level's flow, last frame's flow, and a small search around the
//      best of those.
//   4. edge-aware smoothing of the base-level flow, then a temporal blend with
//      last frame's flow (kept as is when the source repeated a frame)
//   5. blur the input along flow * strength (centred on the current frame, so
//      no extra latency) into `output`
// The two luma pyramids and the two final flows are swapped every frame, so
// last frame's stay alive.
//
// OBS clears every effect parameter when a technique ends, so all parameter
// values live in `pass_state` and run_pass() binds all of them before every
// pass. Never call gs_effect_set_* on this effect directly.

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

#include "xcc-license.h"
#include "xcc-overlay-obs.h"
#include "xcc-ui.h"

#include <windows.h>

#define S_STRENGTH "strength"
#define S_MAX_LENGTH "max_length"
#define S_MOTION_THRESHOLD "threshold"
#define S_SAMPLES "samples"
#define S_EDGE "edge_protect"
#define S_QUALITY "quality"
#define S_SHOW_VECTORS "show_vectors"
#define S_TEMPORAL "temporal"
#define S_SENSITIVITY "sensitivity"

static constexpr int kMaxLevels = 8;
static constexpr uint32_t kMinLevelSize = 8;
// "Motion sensitivity" (0-100, like RSMB's) -> the two base-level thresholds
// of PSEstimate. 70 (RSMB's default) gives 0.1.3's fixed values: a vector
// must match 30% better than "no motion", on patches with a mean deviation of
// at least 0.012. Higher accepts subtler motion (more blur, more risk of the
// wobbly look on noisy or flat areas); lower is calmer.
static float zero_margin_for(float sensitivity)
{
	return std::clamp(0.30f + (70.0f - sensitivity) * 0.006f, 0.05f, 0.9f);
}
static float min_contrast_for(float sensitivity)
{
	return 0.012f * std::exp2((70.0f - sensitivity) / 30.0f);
}
// Same threshold as PSTemporal: below it the source repeated a frame.
static constexpr float kRepeatDiff = 0.00002f;

// GPU timing: D3D11 query results are read this many frames later (the read
// waits for the GPU, which by then has long finished).
static constexpr int kTimerSlots = 6;
static constexpr int kDiffSlots = 4;
static constexpr uint64_t kStatsWindowNs = 500000000ULL; // status panel
static constexpr uint64_t kLogWindowNs = 10000000000ULL; // OBS log
static constexpr int kLagRing = 20;                       // 20 x 0.5 s = 10 s

// What the status panel shows; written on the render thread every 0.5 s.
struct live_stats {
	bool valid = false;
	double gpu_avg_ms = 0, gpu_peak_ms = 0;
	double frames_per_s = 0, repeats_per_s = 0;
	uint32_t lagged_10s = 0;
	uint32_t analysis_w = 0, analysis_h = 0;
	uint64_t updated_ns = 0;
};

struct gpu_slot {
	gs_timer_range_t *range = nullptr;
	gs_timer_t *timer = nullptr;
	bool pending = false;
};

// Accumulates per-frame numbers over a window.
struct stats_window {
	uint64_t start_ns = 0;
	uint32_t frames = 0, repeats = 0, gpu_n = 0;
	double gpu_sum = 0, gpu_peak = 0;
	void reset(uint64_t now)
	{
		*this = stats_window();
		start_ns = now;
	}
};

// Every uniform of flow-blur.effect.
struct pass_state {
	gs_texture_t *image = nullptr, *cur = nullptr, *prev = nullptr, *flow = nullptr;
	gs_texture_t *hist = nullptr, *diff = nullptr;
	struct vec2 src_texel = {}, texel = {}, flow_texel = {}, coarse_size = {}, full_size = {};
	float level_scale = 1.0f, use_prior = 0.0f, use_hist = 0.0f, zero_margin = 0.0f, min_contrast = 0.0f;
	float temporal = 0.0f;
	float strength = 0.0f, max_len = 0.0f, threshold = 0.0f, edge_protect = 0.0f, show_vectors = 0.0f;
	int radius = 1, samples = 4;
};

struct effect_params {
	gs_eparam_t *image = nullptr, *cur = nullptr, *prev = nullptr, *flow = nullptr, *hist = nullptr,
		    *diff = nullptr;
	gs_eparam_t *src_texel = nullptr, *texel = nullptr, *flow_texel = nullptr, *coarse_size = nullptr,
		    *full_size = nullptr;
	gs_eparam_t *level_scale = nullptr, *use_prior = nullptr, *use_hist = nullptr, *zero_margin = nullptr,
		    *min_contrast = nullptr, *temporal = nullptr;
	gs_eparam_t *strength = nullptr, *max_len = nullptr, *threshold = nullptr, *edge_protect = nullptr,
		    *show_vectors = nullptr;
	gs_eparam_t *radius = nullptr, *samples = nullptr;
};

struct flow_blur {
	obs_source_t *source = nullptr;

	gs_effect_t *effect = nullptr;
	effect_params p;
	pass_state st;

	gs_texrender_t *input = nullptr;
	gs_texrender_t *output = nullptr;
	gs_texrender_t *luma[2][kMaxLevels] = {};
	gs_texrender_t *flow[kMaxLevels] = {};
	gs_texrender_t *flow_tmp[kMaxLevels] = {};
	gs_texrender_t *final_flow[2] = {}; // base level; [hist_cur] is written this frame
	gs_texrender_t *diff = nullptr;     // 1x1 frame difference
	int hist_cur = 0;
	bool have_hist = false;

	// geometry
	uint32_t width = 0, height = 0;
	int base_factor = 0;
	int levels = 0;
	uint32_t lw[kMaxLevels] = {}, lh[kMaxLevels] = {};
	int cur = 0; // index of the luma pyramid holding the current frame
	bool have_prev = false;

	// frame bookkeeping
	uint64_t tick = 0;
	uint64_t processed_tick = 0;
	bool output_valid = false;
	bool output_is_input = false;

	// settings
	float strength = 2.0f;
	float max_length = 160.0f;
	float threshold = 0.5f;
	int samples = 32;
	float edge_protect = 0.5f;
	int quality = 1; // base level = input / quality
	bool show_vectors = false;
	float temporal = 0.3f;
	float sensitivity = 100.0f;

	// live status (render thread writes, UI thread reads `stats`)
	uint64_t ui_id = 0;
	std::mutex stats_mutex;
	live_stats stats;
	std::atomic<uint64_t> last_render_ns{0};
	gpu_slot gpu[kTimerSlots];
	int gpu_next = 0;
	gs_stagesurf_t *diff_stage[kDiffSlots] = {};
	bool diff_pending[kDiffSlots] = {};
	int diff_next = 0;
	stats_window win, log_win;
	uint32_t lag_ring[kLagRing] = {};
	int lag_next = 0;
	uint32_t last_lagged = 0;
	bool lag_started = false;
	uint64_t effect_retry_ns = 0;  // 着色器还没解开时，下次再试的时间
	bool effect_logged = false;    // “解不开”只记一次日志
	xccov::ObsWatermark watermark; // 授权失效时铺在画面上的粉色水印
};

// Live filters by status id, for the UI thread. A filter leaves the map before
// it is freed, and FlowBlurStatusHtml reads it under the same lock.
static std::mutex g_registry_mutex;
static std::map<uint64_t, flow_blur *> g_registry;
static std::atomic<uint64_t> g_next_ui_id{1};

/* ------------------------------------------------------------------------ */

static const char *flow_blur_name(void *)
{
	return obs_module_text("FlowMotionBlur");
}

static void flow_blur_update(void *data, obs_data_t *settings)
{
	auto *f = (flow_blur *)data;
	f->strength = (float)obs_data_get_double(settings, S_STRENGTH);
	f->max_length = (float)obs_data_get_int(settings, S_MAX_LENGTH);
	f->threshold = (float)obs_data_get_double(settings, S_MOTION_THRESHOLD);
	f->samples = (int)obs_data_get_int(settings, S_SAMPLES);
	f->edge_protect = (float)obs_data_get_double(settings, S_EDGE);
	f->quality = (int)obs_data_get_int(settings, S_QUALITY);
	if (f->quality != 1 && f->quality != 2 && f->quality != 4 && f->quality != 8)
		f->quality = 4;
	f->show_vectors = obs_data_get_bool(settings, S_SHOW_VECTORS);
	f->temporal = (float)obs_data_get_double(settings, S_TEMPORAL);
	f->sensitivity = (float)obs_data_get_int(settings, S_SENSITIVITY);
}

static void flow_blur_defaults(obs_data_t *settings)
{
	// 0.1.5: the values the user settled on in live tests (RTX 4060, capture
	// card 2034x1440): strength 2.0, full-resolution analysis, sensitivity 100.
	// (The AE preset had RSMB Blur Amount 1.0 and Motion Sensitivity 100.)
	obs_data_set_default_double(settings, S_STRENGTH, 2.0);
	obs_data_set_default_int(settings, S_MAX_LENGTH, 160);
	obs_data_set_default_double(settings, S_MOTION_THRESHOLD, 0.5);
	obs_data_set_default_int(settings, S_SAMPLES, 32);
	obs_data_set_default_double(settings, S_EDGE, 0.5);
	obs_data_set_default_int(settings, S_QUALITY, 1);
	obs_data_set_default_bool(settings, S_SHOW_VECTORS, false);
	obs_data_set_default_double(settings, S_TEMPORAL, 0.3);
	obs_data_set_default_int(settings, S_SENSITIVITY, 100);
}

static std::string status_html(const live_stats &s, bool rendering, uint64_t ui_id)
{
	auto row = [](std::string &html, const char *label, const std::string &value) {
		html += "<tr><td style=\"padding:2px 12px 2px 0px;color:#9a9a9a;\">";
		html += label;
		html += "</td><td style=\"padding:2px 0px;\">";
		html += value;
		html += "</td></tr>";
	};
	auto warn = [](const std::string &text, bool on) {
		return on ? "<span style=\"color:#f5a524;\">" + text + "</span>" : text;
	};
	char buf[256];
	std::string html = "<table cellspacing=\"0\" cellpadding=\"0\"><tr><td colspan=\"2\" style=\"padding:0px 0px 4px 0px;\"><b>";
	html += obs_module_text("Status.Title");
	html += "</b> <span style=\"color:#9a9a9a;\">";
	html += obs_module_text("Status.Hint");
	html += "</span></td></tr>";
	if (!rendering || !s.valid) {
		html += "<tr><td colspan=\"2\" style=\"color:#9a9a9a;\">";
		html += obs_module_text(s.valid ? "Status.Idle" : "Status.Waiting");
		html += "</td></tr>";
	} else {
		snprintf(buf, sizeof(buf), obs_module_text("Status.GpuFmt"), s.gpu_avg_ms, s.gpu_peak_ms);
		row(html, obs_module_text("Status.Gpu"), warn(buf, s.gpu_avg_ms > 8.0));
		const double fresh = std::max(0.0, s.frames_per_s - s.repeats_per_s);
		snprintf(buf, sizeof(buf), obs_module_text("Status.SourceFmt"), (int)std::lround(fresh),
			 (int)std::lround(s.repeats_per_s));
		row(html, obs_module_text("Status.Source"), warn(buf, s.repeats_per_s >= 2.0));
		snprintf(buf, sizeof(buf), obs_module_text("Status.ObsFmt"), (int)std::lround(obs_get_active_fps()),
			 obs_get_average_frame_time_ns() / 1000000.0);
		row(html, obs_module_text("Status.Obs"), buf);
		snprintf(buf, sizeof(buf), obs_module_text("Status.LaggedFmt"), s.lagged_10s);
		row(html, obs_module_text("Status.Lagged"), warn(buf, s.lagged_10s > 0));
		snprintf(buf, sizeof(buf), "%u&#215;%u", s.analysis_w, s.analysis_h);
		row(html, obs_module_text("Status.Analysis"), buf);
	}
	html += "</table>";
	html += StatusUiMarker(ui_id);
	return html;
}

static bool is_rendering(flow_blur *f)
{
	const uint64_t last = f->last_render_ns.load();
	return last && os_gettime_ns() - last < 1000000000ULL;
}

bool FlowBlurStatusHtml(uint64_t id, std::string &out)
{
	live_stats s;
	bool rendering;
	{
		std::lock_guard<std::mutex> lock(g_registry_mutex);
		auto it = g_registry.find(id);
		if (it == g_registry.end())
			return false;
		flow_blur *f = it->second;
		std::lock_guard<std::mutex> stats_lock(f->stats_mutex);
		s = f->stats;
		rendering = is_rendering(f);
	}
	out = status_html(s, rendering, id);
	return true;
}

static bool on_refresh_status(obs_properties_t *, obs_property_t *, void *)
{
	return true; // rebuild the panel, which reads the status again
}

/* ---- "collect logs" button ---------------------------------------------- */

static std::wstring to_wide(const std::string &s)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
	std::wstring w(n > 0 ? n - 1 : 0, L'\0');
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
	return w;
}

static std::wstring parent_dir(std::wstring path, int levels)
{
	while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
		path.pop_back();
	for (int i = 0; i < levels; ++i) {
		const size_t at = path.find_last_of(L"\\/");
		if (at == std::wstring::npos)
			return L"";
		path.resize(at);
	}
	return path;
}

// Plain-text report of every filter instance: settings and live numbers.
static std::string status_report()
{
	std::string out;
	char line[512];
	SYSTEMTIME t;
	GetLocalTime(&t);
	snprintf(line, sizeof(line),
		 "相处OBS实时动态模糊 %s (built against libobs %d.%d), OBS %s\r\n%04d-%02d-%02d %02d:%02d:%02d\r\n\r\n",
		 PLUGIN_VERSION_STRING, LIBOBS_API_MAJOR_VER, LIBOBS_API_MINOR_VER, obs_get_version_string(), t.wYear,
		 t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	out += line;
	snprintf(line, sizeof(line), "OBS: %.1f fps, average render %.2f ms, %u of %u frames lagged since start\r\n\r\n",
		 obs_get_active_fps(), obs_get_average_frame_time_ns() / 1e6, obs_get_lagged_frames(),
		 obs_get_total_frames());
	out += line;

	std::lock_guard<std::mutex> lock(g_registry_mutex);
	snprintf(line, sizeof(line), "%zu filter(s)\r\n", g_registry.size());
	out += line;
	for (auto &entry : g_registry) {
		flow_blur *f = entry.second;
		obs_source_t *parent = obs_filter_get_parent(f->source);
		live_stats s;
		{
			std::lock_guard<std::mutex> stats_lock(f->stats_mutex);
			s = f->stats;
		}
		snprintf(line, sizeof(line),
			 "\r\n== '%s' on source '%s' (%s)\r\n"
			 "input %ux%u, analysis %ux%u, %d levels, rendering now: %s\r\n"
			 "last 0.5 s: GPU %.2f ms (peak %.2f), %.1f frames/s, %.1f repeated/s, %u lagged in 10 s\r\n",
			 obs_source_get_name(f->source), parent ? obs_source_get_name(parent) : "?",
			 obs_source_enabled(f->source) ? "enabled" : "DISABLED", f->width, f->height, f->lw[0], f->lh[0],
			 f->levels, is_rendering(f) ? "yes" : "no", s.gpu_avg_ms, s.gpu_peak_ms, s.frames_per_s,
			 s.repeats_per_s, s.lagged_10s);
		out += line;
		obs_data_t *settings = obs_source_get_settings(f->source);
		if (settings) {
			const char *json = obs_data_get_json(settings);
			out += "settings (only values changed from the defaults): ";
			out += json ? json : "{}";
			out += "\r\n";
			obs_data_release(settings);
		}
	}
	return out;
}

// Writes the report, then runs the plugin's collect-logs.ps1 hidden: it zips
// the report, system info and the latest OBS logs onto the desktop and selects
// the zip in Explorer. Used by the native button and by the Qt header's own.
void FlowBlurCollectLogs()
{
	char *script = obs_module_file("collect-logs.ps1");
	char *config = obs_module_get_config_path(obs_current_module(), "");
	if (!script || !config) {
		blog(LOG_ERROR, "[xcc-motion-blur] collect logs: script or config path missing");
		bfree(script);
		bfree(config);
		return;
	}
	// <config>/obs-studio/plugin_config/xcc-obs-motion-blur/ -> <config>/obs-studio
	const std::wstring config_dir = parent_dir(to_wide(config), 2);
	const std::wstring script_path = to_wide(script);
	bfree(script);
	bfree(config);

	wchar_t exe[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	const std::wstring obs_dir = parent_dir(exe, 3); // ...\bin\64bit\obs64.exe

	wchar_t temp[MAX_PATH] = {};
	GetTempPathW(MAX_PATH, temp);
	const std::wstring status_path =
		std::wstring(temp) + L"xcc-motion-blur-status-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
	const std::string report = status_report();
	if (FILE *fp = _wfopen(status_path.c_str(), L"wb")) {
		fwrite("\xEF\xBB\xBF", 1, 3, fp);
		fwrite(report.data(), 1, report.size(), fp);
		fclose(fp);
	}

	std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
			   script_path + L"\" -ConfigDir \"" + config_dir + L"\" -ObsDir \"" + obs_dir +
			   L"\" -StatusFile \"" + status_path + L"\"";
	if (getenv("FLOW_BLUR_TEST_NO_EXPLORER")) // automated tests: no Explorer window
		cmd += L" -NoExplorer";
	STARTUPINFOW si = {sizeof(si)};
	PROCESS_INFORMATION pi = {};
	if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
			   &pi)) {
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		blog(LOG_INFO, "[xcc-motion-blur] collecting logs onto the desktop");
	} else {
		blog(LOG_ERROR, "[xcc-motion-blur] collect logs: could not start PowerShell (error %lu)", GetLastError());
	}
}

static bool on_collect_logs(obs_properties_t *, obs_property_t *, void *)
{
	FlowBlurCollectLogs();
	return false;
}

// The Qt header's card (xcc-ui.cpp): live numbers of the filter whose panel
// carries `id`. False once that filter is gone.
bool FlowBlurGetCard(uint64_t id, XccCard &out)
{
	live_stats s;
	bool rendering;
	int quality, sensitivity;
	uint32_t w, h;
	{
		std::lock_guard<std::mutex> lock(g_registry_mutex);
		auto it = g_registry.find(id);
		if (it == g_registry.end())
			return false;
		flow_blur *f = it->second;
		std::lock_guard<std::mutex> stats_lock(f->stats_mutex);
		s = f->stats;
		rendering = is_rendering(f);
		quality = f->quality;
		sensitivity = (int)std::lround(f->sensitivity);
		w = f->width;
		h = f->height;
	}
	XccCard c;
	c.kind = !s.valid ? 0 : rendering ? 4 : 1;
	c.gpu_ms = s.gpu_avg_ms;
	c.peak_ms = s.gpu_peak_ms;
	c.source_fps = std::max(0.0, s.frames_per_s - s.repeats_per_s);
	c.repeats = s.repeats_per_s;
	c.obs_fps = obs_get_active_fps();
	c.obs_ms = obs_get_average_frame_time_ns() / 1e6;
	c.lagged = s.lagged_10s;
	char key[32], meta[256];
	snprintf(key, sizeof(key), "Quality.Short.%d", quality);
	if (c.kind == 4)
		snprintf(meta, sizeof(meta), obs_module_text("Card.MetaFmt"), obs_module_text(key), w, h, sensitivity);
	else
		snprintf(meta, sizeof(meta), "%s", obs_module_text(c.kind == 0 ? "Card.WaitingMeta" : "Card.IdleMeta"));
	c.meta = meta;
	out = c;
	return true;
}

// file:/// URL of 使用说明.txt in the plugin's data folder, or "" if it is not there.
static std::string guide_url()
{
	char *rel = obs_module_file("使用说明.txt");
	if (!rel)
		return {};
	const std::wstring wrel = to_wide(rel);
	bfree(rel);
	wchar_t full[MAX_PATH * 2] = {};
	if (!GetFullPathNameW(wrel.c_str(), (DWORD)std::size(full), full, nullptr))
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, full, -1, nullptr, 0, nullptr, nullptr);
	std::string utf8(n > 0 ? n - 1 : 0, '\0');
	if (n > 0)
		WideCharToMultiByte(CP_UTF8, 0, full, -1, utf8.data(), n, nullptr, nullptr);
	std::string url = "file:///";
	for (char c : utf8) {
		if (c == '\\')
			url += '/';
		else if (c == ' ')
			url += "%20";
		else if (c == '"')
			url += "%22";
		else
			url += c;
	}
	return url;
}

/* ---- 授权（开源版恒为已授权） ----------------------------------------------------------------- */

std::string LicenseCodeText(const std::string &code)
{
	const std::string key = "License.Code." + code;
	const char *text = obs_module_text(key.c_str());
	if (text && key != text)
		return text;
	char buf[512];
	snprintf(buf, sizeof(buf), obs_module_text("License.Code.other"), code.c_str());
	return buf;
}

// 纯文字面板（OBS 的 Qt 版本不兼容时）里的授权说明
static std::string license_html()
{
	const xcclic::Status s = xcclic::GetStatus();
	std::string msg;
	if (!s.submitError.empty())
		msg = LicenseCodeText(s.submitError);
	else if (s.state == xcclic::State::Rejected)
		msg = LicenseCodeText(s.reason);
	else if (s.state == xcclic::State::Offline)
		msg = obs_module_text("License.Offline");
	else if (s.state == xcclic::State::NoKey)
		msg = obs_module_text("License.NoKey");
	else
		msg = obs_module_text("License.CheckingMsg");
	std::string html = "<b style=\"color:#ff8cc0;\">";
	html += obs_module_text("License.TitleNoKey");
	html += "</b><br><span style=\"color:#c9bfd0;\">" + msg + "</span><br><span style=\"color:#8f92a0;\">";
	char buf[128];
	snprintf(buf, sizeof(buf), obs_module_text("License.MachineFmt"), xcclic::MachineShort().c_str());
	html += buf;
	html += "</span>";
	return html;
}

static bool on_license_activate(obs_properties_t *, obs_property_t *, void *data)
{
	auto *f = (flow_blur *)data;
	if (!f)
		return false;
	obs_data_t *settings = obs_source_get_settings(f->source);
	xcclic::SubmitKey(obs_data_get_string(settings, "license_key"));
	obs_data_set_string(settings, "license_key", ""); // 卡密不留在场景文件里
	obs_data_release(settings);
	return true;
}

static obs_properties_t *flow_blur_properties(void *data)
{
	auto *f = (flow_blur *)data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	// 没有 Qt 面板时，用 OBS 原生控件激活（有 Qt 面板时激活框画在面板头部）
	if (f && !XccUiActive() && !xcclic::Licensed()) {
		p = obs_properties_add_text(props, "license_info", license_html().c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_word_wrap(p, true);
		obs_properties_add_text(props, "license_key", obs_module_text("License.Placeholder"), OBS_TEXT_DEFAULT);
		obs_properties_add_button2(props, "license_activate", obs_module_text("License.Activate"),
					   on_license_activate, f);
	}

	// Status (text; the Qt header replaces it with the banner and the card) and
	// the two buttons (the header draws its own, left-aligned, and hides these).
	if (f) {
		std::string html;
		if (FlowBlurStatusHtml(f->ui_id, html)) {
			p = obs_properties_add_text(props, "status", html.c_str(), OBS_TEXT_INFO);
			obs_property_text_set_info_word_wrap(p, false);
		}
		obs_properties_add_button2(props, "refresh_status", obs_module_text("Status.Refresh"), on_refresh_status,
					   nullptr);
		p = obs_properties_add_button2(props, "collect_logs", obs_module_text("CollectLogs"), on_collect_logs,
					       nullptr);
		obs_property_set_long_description(p, obs_module_text("CollectLogs.Tip"));
	}

	// Effect: the three most used settings
	obs_properties_t *effect = obs_properties_create();
	p = obs_properties_add_float_slider(effect, S_STRENGTH, obs_module_text("Strength"), 0.0, 3.0, 0.05);
	obs_property_set_long_description(p, obs_module_text("Strength.Tip"));
	p = obs_properties_add_int_slider(effect, S_SENSITIVITY, obs_module_text("Sensitivity"), 0, 100, 1);
	obs_property_set_long_description(p, obs_module_text("Sensitivity.Tip"));
	p = obs_properties_add_int_slider(effect, S_MAX_LENGTH, obs_module_text("MaxLength"), 8, 400, 1);
	obs_property_int_set_suffix(p, " px");
	obs_property_set_long_description(p, obs_module_text("MaxLength.Tip"));
	obs_properties_add_group(props, "grp_effect", obs_module_text("Group.Effect"), OBS_GROUP_NORMAL, effect);

	// Quality and performance
	obs_properties_t *quality = obs_properties_create();
	p = obs_properties_add_list(quality, S_QUALITY, obs_module_text("Quality"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, obs_module_text("Quality.Full"), 1);
	obs_property_list_add_int(p, obs_module_text("Quality.High"), 2);
	obs_property_list_add_int(p, obs_module_text("Quality.Medium"), 4);
	obs_property_list_add_int(p, obs_module_text("Quality.Low"), 8);
	obs_property_set_long_description(p, obs_module_text("Quality.Tip"));
	p = obs_properties_add_int_slider(quality, S_SAMPLES, obs_module_text("Samples"), 4, 64, 1);
	obs_property_set_long_description(p, obs_module_text("Samples.Tip"));
	obs_properties_add_group(props, "grp_quality", obs_module_text("Group.Quality"), OBS_GROUP_NORMAL, quality);

	// Advanced: rarely needed
	obs_properties_t *advanced = obs_properties_create();
	p = obs_properties_add_float_slider(advanced, S_MOTION_THRESHOLD, obs_module_text("Threshold"), 0.0, 10.0, 0.1);
	obs_property_float_set_suffix(p, " px");
	obs_property_set_long_description(p, obs_module_text("Threshold.Tip"));
	p = obs_properties_add_float_slider(advanced, S_EDGE, obs_module_text("EdgeProtect"), 0.0, 1.0, 0.05);
	obs_property_set_long_description(p, obs_module_text("EdgeProtect.Tip"));
	p = obs_properties_add_float_slider(advanced, S_TEMPORAL, obs_module_text("Temporal"), 0.0, 0.8, 0.05);
	obs_property_set_long_description(p, obs_module_text("Temporal.Tip"));
	obs_properties_add_bool(advanced, S_SHOW_VECTORS, obs_module_text("ShowVectors"));
	obs_properties_add_group(props, "grp_advanced", obs_module_text("Group.Advanced"), OBS_GROUP_NORMAL, advanced);

	// Footer: hint, the guide (使用说明.txt shipped with the plugin) and the
	// after-sales contact. The Qt module makes the link clickable.
	std::string foot = "<span style=\"color:#8f92a0;\">";
	foot += obs_module_text("Foot.Hint");
	if (const std::string guide = guide_url(); !guide.empty()) {
		foot += " · <a href=\"" + guide + "\" style=\"color:#ff8cc0;text-decoration:none;\">";
		foot += obs_module_text("Foot.Guide");
		foot += "</a>";
	}
	// the contact gets its own line, so it never breaks in the middle (Qt rich
	// text ignores white-space:nowrap on inline text)
	foot += "<br>";
	foot += obs_module_text("Foot.Support");
	foot += "</span>";
	foot += StatusUiFootMarker();
	p = obs_properties_add_text(props, "foot", foot.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	return props;
}

/* ------------------------------------------------------------------------ */

static void free_textures(flow_blur *f)
{
	auto kill = [](gs_texrender_t *&t) {
		if (t)
			gs_texrender_destroy(t);
		t = nullptr;
	};
	kill(f->input);
	kill(f->output);
	for (int i = 0; i < kMaxLevels; ++i) {
		kill(f->luma[0][i]);
		kill(f->luma[1][i]);
		kill(f->flow[i]);
		kill(f->flow_tmp[i]);
	}
	kill(f->final_flow[0]);
	kill(f->final_flow[1]);
	kill(f->diff);
	for (gpu_slot &slot : f->gpu) {
		if (slot.timer)
			gs_timer_destroy(slot.timer);
		if (slot.range)
			gs_timer_range_destroy(slot.range);
		slot = gpu_slot();
	}
	for (gs_stagesurf_t *&stage : f->diff_stage) {
		if (stage)
			gs_stagesurface_destroy(stage);
		stage = nullptr;
	}
}

// 开源版：着色器是明文 flow-blur.effect，直接读出来编译。要在图形线程里调用（render 里）。
static void load_effect(flow_blur *f)
{
	char *path = obs_module_file("flow-blur.effect");
	if (!path) {
		if (!f->effect_logged)
			blog(LOG_ERROR, "[xcc-motion-blur] flow-blur.effect not found in the plugin's data folder");
		f->effect_logged = true;
		return;
	}
	char *errors = nullptr;
	f->effect = gs_effect_create_from_file(path, &errors);
	if (!f->effect)
		blog(LOG_ERROR, "[xcc-motion-blur] could not compile the shader: %s", errors ? errors : "(no details)");
	else
		blog(LOG_INFO, "[xcc-motion-blur] shader loaded");
	bfree(errors);
	bfree(path);
	if (!f->effect)
		return;
	auto param = [f](const char *name) {
		gs_eparam_t *p = gs_effect_get_param_by_name(f->effect, name);
		if (!p)
			blog(LOG_ERROR, "[xcc-motion-blur] effect parameter '%s' missing", name);
		return p;
	};
	effect_params &p = f->p;
	p.image = param("image");
	p.cur = param("cur_tex");
	p.prev = param("prev_tex");
	p.flow = param("flow_tex");
	p.hist = param("hist_tex");
	p.diff = param("diff_tex");
	p.src_texel = param("src_texel");
	p.texel = param("texel");
	p.flow_texel = param("flow_texel");
	p.coarse_size = param("coarse_size");
	p.full_size = param("full_size");
	p.level_scale = param("level_scale");
	p.use_prior = param("use_prior");
	p.use_hist = param("use_hist");
	p.zero_margin = param("zero_margin");
	p.min_contrast = param("min_contrast");
	p.temporal = param("temporal");
	p.strength = param("strength");
	p.max_len = param("max_len");
	p.threshold = param("threshold");
	p.edge_protect = param("edge_protect");
	p.show_vectors = param("show_vectors");
	p.radius = param("radius");
	p.samples = param("samples");
}

static void *flow_blur_create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new flow_blur();
	f->source = source;
	obs_enter_graphics();
	if (xcclic::Licensed())
		load_effect(f); // 没授权时先不解（钥匙还没下来），render 里拿到钥匙再解
	f->input = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->output = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	for (int i = 0; i < kMaxLevels; ++i) {
		f->luma[0][i] = gs_texrender_create(GS_R32F, GS_ZS_NONE);
		f->luma[1][i] = gs_texrender_create(GS_R32F, GS_ZS_NONE);
		f->flow[i] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
		f->flow_tmp[i] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	}
	f->final_flow[0] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->final_flow[1] = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->diff = gs_texrender_create(GS_R32F, GS_ZS_NONE);
	obs_leave_graphics();
	flow_blur_update(f, settings);
	f->ui_id = g_next_ui_id++;
	{
		std::lock_guard<std::mutex> lock(g_registry_mutex);
		g_registry[f->ui_id] = f;
	}
	return f;
}

static void flow_blur_destroy(void *data)
{
	auto *f = (flow_blur *)data;
	{
		std::lock_guard<std::mutex> lock(g_registry_mutex);
		g_registry.erase(f->ui_id);
	}
	obs_enter_graphics();
	free_textures(f);
	f->watermark.Release();
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	delete f;
}

static void flow_blur_tick(void *data, float)
{
	auto *f = (flow_blur *)data;
	++f->tick;
}

/* ------------------------------------------------------------------------ */

// Binds every uniform from f->st. Textures that a pass does not use may be
// null; ones it uses are always set by the caller.
static void bind_state(flow_blur *f)
{
	const pass_state &s = f->st;
	const effect_params &p = f->p;
	auto tex = [](gs_eparam_t *param, gs_texture_t *t) {
		if (param)
			gs_effect_set_texture(param, t);
	};
	auto v2 = [](gs_eparam_t *param, const struct vec2 &v) {
		if (param)
			gs_effect_set_vec2(param, &v);
	};
	auto fl = [](gs_eparam_t *param, float v) {
		if (param)
			gs_effect_set_float(param, v);
	};
	auto in = [](gs_eparam_t *param, int v) {
		if (param)
			gs_effect_set_int(param, v);
	};
	tex(p.image, s.image);
	tex(p.cur, s.cur);
	tex(p.prev, s.prev);
	tex(p.flow, s.flow);
	tex(p.hist, s.hist);
	tex(p.diff, s.diff);
	v2(p.src_texel, s.src_texel);
	v2(p.texel, s.texel);
	v2(p.flow_texel, s.flow_texel);
	v2(p.coarse_size, s.coarse_size);
	v2(p.full_size, s.full_size);
	fl(p.level_scale, s.level_scale);
	fl(p.use_prior, s.use_prior);
	fl(p.use_hist, s.use_hist);
	fl(p.zero_margin, s.zero_margin);
	fl(p.min_contrast, s.min_contrast);
	fl(p.temporal, s.temporal);
	fl(p.strength, s.strength);
	fl(p.max_len, s.max_len);
	fl(p.threshold, s.threshold);
	fl(p.edge_protect, s.edge_protect);
	fl(p.show_vectors, s.show_vectors);
	in(p.radius, s.radius);
	in(p.samples, s.samples);
}

// Draws one full-target quad with `tech` into `tr` (w x h), all uniforms
// bound from f->st.
static gs_texture_t *run_pass(flow_blur *f, gs_texrender_t *tr, uint32_t w, uint32_t h, const char *tech)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return nullptr;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	bind_state(f);
	while (gs_effect_loop(f->effect, tech))
		gs_draw_sprite(nullptr, 0, w, h);
	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

// Renders the filter's target into f->input (same approach as OBS's own
// filter helper: a synchronous direct parent goes through the default render).
static gs_texture_t *render_input(flow_blur *f, obs_source_t *target, uint32_t w, uint32_t h)
{
	gs_texrender_reset(f->input);
	if (!gs_texrender_begin(f->input, w, h))
		return nullptr;
	obs_source_t *parent = obs_filter_get_parent(f->source);
	const uint32_t flags = obs_source_get_output_flags(target);
	const bool custom_draw = (flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
	const bool async = (flags & OBS_SOURCE_ASYNC) != 0;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	if (target == parent && !custom_draw && !async)
		obs_source_default_render(target);
	else
		obs_source_video_render(target);
	gs_texrender_end(f->input);
	return gs_texrender_get_texture(f->input);
}

static void layout_levels(flow_blur *f, uint32_t w, uint32_t h)
{
	f->width = w;
	f->height = h;
	f->base_factor = f->quality;
	uint32_t lw = std::max<uint32_t>(1, w / (uint32_t)f->quality);
	uint32_t lh = std::max<uint32_t>(1, h / (uint32_t)f->quality);
	f->levels = 0;
	while (f->levels < kMaxLevels) {
		f->lw[f->levels] = lw;
		f->lh[f->levels] = lh;
		++f->levels;
		if (lw / 2 < kMinLevelSize || lh / 2 < kMinLevelSize)
			break;
		lw /= 2;
		lh /= 2;
	}
	f->have_prev = false;
	f->have_hist = false;
}

static bool build_pyramid(flow_blur *f, gs_texture_t *input, int set)
{
	pass_state &s = f->st;
	// level 0 from the full-resolution colour image: 4 bilinear taps, each a
	// 2x2 average, spread (factor / 4) source texels from the centre.
	const float spread = (float)f->base_factor / 4.0f;
	s.image = input;
	vec2_set(&s.src_texel, spread / (float)f->width, spread / (float)f->height);
	gs_texture_t *prev = run_pass(f, f->luma[set][0], f->lw[0], f->lh[0], "LumaFromColor");
	if (!prev)
		return false;
	for (int l = 1; l < f->levels; ++l) {
		s.image = prev;
		prev = run_pass(f, f->luma[set][l], f->lw[l], f->lh[l], "LumaDown");
		if (!prev)
			return false;
	}
	return true;
}

// Returns this frame's final flow (base level, full-resolution pixels).
static gs_texture_t *estimate_flow(flow_blur *f)
{
	pass_state &s = f->st;
	const int cur = f->cur, prv = f->cur ^ 1;
	const int top = f->levels - 1;
	gs_texture_t *hist = f->have_hist ? gs_texrender_get_texture(f->final_flow[f->hist_cur ^ 1]) : nullptr;

	// 1x1 mean difference at the coarsest level: zero on a repeated frame
	s.cur = gs_texrender_get_texture(f->luma[cur][top]);
	s.prev = gs_texrender_get_texture(f->luma[prv][top]);
	vec2_set(&s.coarse_size, (float)f->lw[top], (float)f->lh[top]);
	gs_texture_t *diff = run_pass(f, f->diff, 1, 1, "FrameDiff");
	if (!diff)
		return nullptr;

	// Textures a pass references must be valid even when its branch is off.
	gs_texture_t *any_tex = gs_texrender_get_texture(f->luma[cur][0]);
	s.hist = hist ? hist : any_tex;
	s.diff = diff;
	s.use_hist = hist ? 1.0f : 0.0f;
	s.temporal = f->temporal;

	gs_texture_t *coarser = nullptr;
	for (int l = top; l >= 0; --l) {
		const uint32_t w = f->lw[l], h = f->lh[l];
		s.cur = gs_texrender_get_texture(f->luma[cur][l]);
		s.prev = gs_texrender_get_texture(f->luma[prv][l]);
		vec2_set(&s.texel, 1.0f / (float)w, 1.0f / (float)h);
		s.level_scale = (float)w / (float)f->width;
		// coarsest level: wide search (4 px there = several hundred px at
		// full resolution); finer levels only refine the coarser result
		s.radius = l == top ? 4 : 1;
		// "is it really motion?" decision only where the final call is made
		s.zero_margin = l == 0 ? zero_margin_for(f->sensitivity) : 0.0f;
		s.min_contrast = min_contrast_for(f->sensitivity);
		s.use_prior = coarser ? 1.0f : 0.0f;
		if (coarser) {
			s.flow = coarser;
			vec2_set(&s.flow_texel, 1.0f / (float)f->lw[l + 1], 1.0f / (float)f->lh[l + 1]);
		} else {
			s.flow = any_tex;
			vec2_set(&s.flow_texel, 1.0f / (float)w, 1.0f / (float)h);
		}
		gs_texture_t *raw = run_pass(f, f->flow_tmp[l], w, h, "Estimate");
		if (!raw)
			return nullptr;
		s.flow = raw;
		coarser = run_pass(f, f->flow[l], w, h, "Median");
		if (!coarser)
			return nullptr;
	}

	// Edge-aware smoothing at the base level (s.cur / s.texel are the base
	// level's from the last loop iteration).
	s.flow = coarser;
	gs_texture_t *smooth = run_pass(f, f->flow_tmp[0], f->lw[0], f->lh[0], "Smooth");
	if (!smooth)
		return nullptr;

	// Temporal blend with last frame's flow into this frame's history slot.
	s.flow = smooth;
	gs_texture_t *final_tex = run_pass(f, f->final_flow[f->hist_cur], f->lw[0], f->lh[0], "Temporal");
	if (!final_tex)
		return nullptr;
	f->have_hist = true;
	f->hist_cur ^= 1;
	return final_tex;
}

static gs_texture_t *blur(flow_blur *f, gs_texture_t *input, gs_texture_t *flow)
{
	pass_state &s = f->st;
	s.image = input;
	s.flow = flow;
	vec2_set(&s.full_size, (float)f->width, (float)f->height);
	s.strength = f->strength;
	s.max_len = f->max_length;
	s.threshold = f->threshold;
	s.samples = f->samples;
	s.edge_protect = f->edge_protect;
	s.show_vectors = f->show_vectors ? 1.0f : 0.0f;
	return run_pass(f, f->output, f->width, f->height, "Blur");
}

/* ---- statistics --------------------------------------------------------- */

// Reads the GPU time of the frame timed kTimerSlots frames ago (if any) and
// starts timing this frame in the same slot. Returns the slot to end.
static gpu_slot *gpu_timer_begin(flow_blur *f)
{
	gpu_slot &slot = f->gpu[f->gpu_next];
	f->gpu_next = (f->gpu_next + 1) % kTimerSlots;
	if (slot.pending) {
		bool disjoint = true;
		uint64_t freq = 0, ticks = 0;
		if (gs_timer_range_get_data(slot.range, &disjoint, &freq) && !disjoint && freq &&
		    gs_timer_get_data(slot.timer, &ticks)) {
			const double ms = (double)ticks * 1000.0 / (double)freq;
			for (stats_window *w : {&f->win, &f->log_win}) {
				w->gpu_sum += ms;
				w->gpu_n++;
				w->gpu_peak = std::max(w->gpu_peak, ms);
			}
		}
		slot.pending = false;
	}
	if (!slot.range)
		slot.range = gs_timer_range_create();
	if (!slot.timer)
		slot.timer = gs_timer_create();
	if (!slot.range || !slot.timer)
		return nullptr;
	gs_timer_range_begin(slot.range);
	gs_timer_begin(slot.timer);
	return &slot;
}

static void gpu_timer_end(gpu_slot *slot)
{
	if (!slot)
		return;
	gs_timer_end(slot->timer);
	gs_timer_range_end(slot->range);
	slot->pending = true;
}

// Copies this frame's 1x1 frame difference to a staging surface and reads the
// one staged kDiffSlots frames ago: counts repeated source frames.
static void count_repeat(flow_blur *f, gs_texture_t *diff)
{
	const int i = f->diff_next;
	f->diff_next = (f->diff_next + 1) % kDiffSlots;
	if (f->diff_pending[i] && f->diff_stage[i]) {
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(f->diff_stage[i], &data, &linesize)) {
			if (*(const float *)data < kRepeatDiff) {
				f->win.repeats++;
				f->log_win.repeats++;
			}
			gs_stagesurface_unmap(f->diff_stage[i]);
		}
		f->diff_pending[i] = false;
	}
	if (!diff)
		return;
	if (!f->diff_stage[i])
		f->diff_stage[i] = gs_stagesurface_create(1, 1, GS_R32F);
	if (f->diff_stage[i]) {
		gs_stage_texture(f->diff_stage[i], diff);
		f->diff_pending[i] = true;
	}
}

// Once per processed frame, after the GPU work was queued.
static void update_stats(flow_blur *f, uint64_t now)
{
	f->last_render_ns = now;
	if (!f->win.start_ns)
		f->win.reset(now);
	if (!f->log_win.start_ns)
		f->log_win.reset(now);
	f->win.frames++;
	f->log_win.frames++;

	const uint64_t elapsed = now - f->win.start_ns;
	if (elapsed >= kStatsWindowNs) {
		// OBS's own lagged-frame counter, summed over the last 10 s
		const uint32_t lagged = obs_get_lagged_frames();
		f->lag_ring[f->lag_next] = f->lag_started ? lagged - f->last_lagged : 0;
		f->lag_next = (f->lag_next + 1) % kLagRing;
		f->last_lagged = lagged;
		f->lag_started = true;
		uint32_t lagged_10s = 0;
		for (uint32_t v : f->lag_ring)
			lagged_10s += v;

		const double secs = (double)elapsed / 1e9;
		live_stats s;
		s.valid = true;
		s.gpu_avg_ms = f->win.gpu_n ? f->win.gpu_sum / f->win.gpu_n : 0.0;
		s.gpu_peak_ms = f->win.gpu_peak;
		s.frames_per_s = f->win.frames / secs;
		s.repeats_per_s = f->win.repeats / secs;
		s.lagged_10s = lagged_10s;
		s.analysis_w = f->lw[0];
		s.analysis_h = f->lh[0];
		s.updated_ns = now;
		{
			std::lock_guard<std::mutex> lock(f->stats_mutex);
			f->stats = s;
		}
		f->win.reset(now);
	}

	const uint64_t log_elapsed = now - f->log_win.start_ns;
	if (log_elapsed >= kLogWindowNs) {
		const double secs = (double)log_elapsed / 1e9;
		const stats_window &w = f->log_win;
		obs_source_t *parent = obs_filter_get_parent(f->source);
		blog(LOG_INFO,
		     "[xcc-motion-blur] '%s': GPU %.2f ms (peak %.2f), source %.1f fps (%.1f repeated/s), "
		     "OBS %.1f fps render %.2f ms, %u lagged in 10 s, analysis %ux%u",
		     parent ? obs_source_get_name(parent) : "?", w.gpu_n ? w.gpu_sum / w.gpu_n : 0.0, w.gpu_peak,
		     (w.frames - w.repeats) / secs, w.repeats / secs, obs_get_active_fps(),
		     obs_get_average_frame_time_ns() / 1e6, f->stats.lagged_10s, f->lw[0], f->lh[0]);
		f->log_win.reset(now);
	}
}

// Runs the whole pipeline for this frame. Leaves f->output (or f->input when
// there is nothing to blur yet) ready to draw.
static bool process_frame(flow_blur *f, obs_source_t *target, uint32_t w, uint32_t h)
{
	if (w != f->width || h != f->height || f->quality != f->base_factor)
		layout_levels(f, w, h);
	// The source was not drawn last frame (hidden, or another scene): last
	// frame's pyramid is stale, start over instead of blurring a jump.
	if (f->processed_tick + 1 != f->tick) {
		f->have_prev = false;
		f->have_hist = false;
	}

	gs_texture_t *input = render_input(f, target, w, h);
	if (!input)
		return false;
	f->output_is_input = true;
	if (!build_pyramid(f, input, f->cur))
		return true;

	gs_texture_t *diff = nullptr;
	if (f->have_prev && (f->strength > 0.0f || f->show_vectors)) {
		gs_texture_t *flow = estimate_flow(f);
		if (flow) {
			diff = gs_texrender_get_texture(f->diff);
			if (blur(f, input, flow))
				f->output_is_input = false;
		}
	} else {
		f->have_hist = false;
	}
	count_repeat(f, diff);
	f->have_prev = true;
	f->cur ^= 1;
	return true;
}

static void draw_texture(gs_texture_t *tex, uint32_t w, uint32_t h)
{
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
	const char *tech = "Draw";
	switch (gs_get_color_space()) {
	case GS_CS_SRGB_16F:
	case GS_CS_709_EXTENDED:
		gs_effect_set_texture_srgb(image, tex);
		break;
	case GS_CS_709_SCRGB:
		gs_effect_set_texture_srgb(image, tex);
		gs_effect_set_float(gs_effect_get_param_by_name(effect, "multiplier"),
				    obs_get_video_sdr_white_level() / 80.0f);
		tech = "DrawMultiply";
		break;
	default:
		gs_effect_set_texture(image, tex);
		break;
	}
	while (gs_effect_loop(effect, tech))
		gs_draw_sprite(tex, 0, w, h);
}

static void flow_blur_render(void *data, gs_effect_t *)
{
	auto *f = (flow_blur *)data;
	// 没有有效授权（未激活、断网、到期、停用）：画面不做处理，上面铺一层粉色水印。
	// 同时丢掉已解开的着色器，恢复时必须重新拿钥匙解一次（光改“已授权”标志解不出来）。
	if (!xcclic::Licensed()) {
		if (f->effect) {
			gs_effect_destroy(f->effect);
			f->effect = nullptr;
			f->effect_logged = false;
			f->effect_retry_ns = 0;
		}
		obs_source_skip_video_filter(f->source);
		obs_source_t *t = obs_filter_get_target(f->source);
		if (t)
			f->watermark.Draw(xccov::Theme::Xcc, obs_source_get_base_width(t), obs_source_get_base_height(t));
		return;
	}
	// 授权有效但着色器还没解开：拿到钥匙后解（最多每秒试一次）
	if (!f->effect) {
		const uint64_t now_ns = os_gettime_ns();
		if (now_ns >= f->effect_retry_ns) {
			f->effect_retry_ns = now_ns + 1000000000ULL;
			load_effect(f);
		}
	}
	obs_source_t *target = obs_filter_get_target(f->source);
	const uint32_t w = target ? obs_source_get_base_width(target) : 0;
	const uint32_t h = target ? obs_source_get_base_height(target) : 0;
	if (!f->effect || !target || !w || !h) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);

	if (f->processed_tick != f->tick || !f->output_valid) {
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		gpu_slot *timing = gpu_timer_begin(f);
		f->output_valid = process_frame(f, target, w, h);
		gpu_timer_end(timing);
		gs_blend_state_pop();
		f->processed_tick = f->tick;
		update_stats(f, os_gettime_ns());
	}

	if (f->output_valid) {
		gs_texture_t *tex = gs_texrender_get_texture(f->output_is_input ? f->input : f->output);
		if (tex)
			draw_texture(tex, w, h);
	}
	gs_enable_framebuffer_srgb(srgb);
	if (!f->output_valid)
		obs_source_skip_video_filter(f->source);
}

void flow_blur_register_filter()
{
	struct obs_source_info info = {};
	info.id = "flow_motion_blur_filter";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = flow_blur_name;
	info.create = flow_blur_create;
	info.destroy = flow_blur_destroy;
	info.update = flow_blur_update;
	info.get_defaults = flow_blur_defaults;
	info.get_properties = flow_blur_properties;
	info.video_tick = flow_blur_tick;
	info.video_render = flow_blur_render;
	obs_register_source(&info);
}
