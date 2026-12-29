// 相处OBS实时动态模糊 installer (modified 2026-12-30 by 相处/XCC from the SL VELOX
// open-source edition, GPL-2.0-or-later; rebrand only, install logic unchanged): a borderless
// window hosting WebView2 with the approved installer design (ui\index.html +
// app.js, embedded as resources), and the install logic of
// package\tools\install.ps1 in native code.
//
// What it installs (the "payload") is normally packed into the end of this exe by
// tools\build.ps1 (see "payload packed into the exe" below) and unpacked into a
// temp folder when installing. Without a packed payload it looks next to itself:
//   复制到OBS文件夹\         obs-plugins\..., data\...   -> copied into the OBS folder
//   用户协议.txt (optional)  shown on the agreement page instead of the built-in text
//   使用说明.txt (optional)  "查看使用说明" on the last page opens it
//
// Command line:
//   --payload <dir>             take the plugin folder from <dir> instead (testing)
//   --copy-tree <src> <dst>     elevated helper: copy the folder <src> into <dst>, exit 0 on success
//   --auto-install <obs>        start installing into <obs> once the page is up (testing)

#include <windows.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <wrl.h>

#include <WebView2.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "resource.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kHost[] = L"https://setup.xcc-obs-motion-blur/";
constexpr int kWidth = 880, kHeight = 572; // CSS px of the design
constexpr UINT WM_APP_POST = WM_APP + 1;  // lParam: std::wstring* JSON for the page
constexpr wchar_t kPluginFolder[] = L"复制到OBS文件夹";
constexpr wchar_t kPluginDll[] = L"obs-plugins\\64bit\\xcc-obs-motion-blur.dll";
constexpr wchar_t kVersion[] = L"0.2.4";
constexpr wchar_t kTitle[] = L"相处OBS实时动态模糊 安装程序";

HWND g_wnd = nullptr;
ComPtr<ICoreWebView2Environment> g_env;
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_web;
std::wstring g_payload; // folder holding the plugin folder
std::wstring g_autoObs; // --auto-install
DWORD g_waitPid = 0;     // --wait-pid: 插件自动更新时，等这个 OBS 进程退出后再装
int g_waitTicks = 0;
std::atomic<bool> g_installing{false};
std::thread g_worker;
FILE *g_log = nullptr;

// ---- payload packed into the exe ------------------------------------------
// build.ps1 appends:  [file data ...][index][trailer]
//   index:   u32 count, then per file: u16 name length (UTF-16 units), the UTF-16 name
//            ("复制到OBS文件夹\obs-plugins\64bit\..."), u64 offset (from the first file), u64 size
//   trailer: "XCCPAYL1", u64 offset of the first file, u64 offset of the index (both from the start of the exe)
struct PackedFile {
	std::wstring name;
	uint64_t offset, size;
};
std::vector<PackedFile> g_packed; // not empty = the payload is inside the exe
uint64_t g_packBase = 0;
std::wstring g_unpackDir; // temp folder the packed payload is unpacked to (deleted on exit)
bool g_unpacked = false;

/* ------------------------------------------------------------------------ */
/* small helpers                                                             */

void Log(const wchar_t *fmt, ...)
{
	if (!g_log)
		return;
	SYSTEMTIME t;
	GetLocalTime(&t);
	fwprintf(g_log, L"[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	va_list ap;
	va_start(ap, fmt);
	vfwprintf(g_log, fmt, ap);
	va_end(ap);
	fputwc(L'\n', g_log);
	fflush(g_log);
}

std::wstring ExeDir()
{
	wchar_t path[MAX_PATH * 4];
	const DWORD n = GetModuleFileNameW(nullptr, path, (DWORD)std::size(path));
	std::wstring p(path, n);
	return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring Join(const std::wstring &a, const std::wstring &b)
{
	if (a.empty())
		return b;
	return (a.back() == L'\\' || a.back() == L'/') ? a + b : a + L"\\" + b;
}

bool IsFile(const std::wstring &p)
{
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool IsDir(const std::wstring &p)
{
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring SelfPath()
{
	wchar_t path[MAX_PATH * 4];
	const DWORD n = GetModuleFileNameW(nullptr, path, (DWORD)std::size(path));
	return std::wstring(path, n);
}

bool ReadAt(HANDLE f, uint64_t at, void *buf, DWORD n)
{
	LARGE_INTEGER pos;
	pos.QuadPart = (LONGLONG)at;
	DWORD got = 0;
	return SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) && ReadFile(f, buf, n, &got, nullptr) && got == n;
}

// Reads the index of the payload packed into this exe (if there is one).
void LoadPackIndex()
{
	HANDLE f = CreateFileW(SelfPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE)
		return;
	LARGE_INTEGER size{};
	struct {
		char magic[8];
		uint64_t base, index;
	} tail{};
	std::vector<char> idx;
	if (GetFileSizeEx(f, &size) && size.QuadPart > (LONGLONG)sizeof(tail) &&
	    ReadAt(f, (uint64_t)size.QuadPart - sizeof(tail), &tail, sizeof(tail)) && !memcmp(tail.magic, "XCCPAYL1", 8) &&
	    tail.index < (uint64_t)size.QuadPart - sizeof(tail) &&
	    (uint64_t)size.QuadPart - sizeof(tail) - tail.index < (64u << 20)) {
		idx.resize((size_t)((uint64_t)size.QuadPart - sizeof(tail) - tail.index));
		if (!ReadAt(f, tail.index, idx.data(), (DWORD)idx.size()))
			idx.clear();
	}
	CloseHandle(f);
	size_t p = 0;
	auto take = [&](void *dst, size_t n) {
		if (p + n > idx.size())
			return false;
		memcpy(dst, idx.data() + p, n);
		p += n;
		return true;
	};
	uint32_t count = 0;
	if (!take(&count, 4))
		return;
	std::vector<PackedFile> files;
	for (uint32_t i = 0; i < count; ++i) {
		uint16_t len = 0;
		PackedFile pf;
		if (!take(&len, 2))
			return;
		pf.name.resize(len);
		if (!take(pf.name.data(), len * 2u) || !take(&pf.offset, 8) || !take(&pf.size, 8))
			return;
		files.push_back(std::move(pf));
	}
	g_packed = std::move(files);
	g_packBase = tail.base;
}

const PackedFile *FindPacked(const std::wstring &name)
{
	for (const PackedFile &pf : g_packed)
		if (_wcsicmp(pf.name.c_str(), name.c_str()) == 0)
			return &pf;
	return nullptr;
}

bool MakeDirs(const std::wstring &dir);

// Writes packed files into g_unpackDir: all of them, or only the one named `only`.
// progress(done bytes, total bytes) is called while copying.
bool Unpack(const std::wstring &only, const std::function<void(uint64_t, uint64_t)> &progress, std::wstring &err)
{
	HANDLE f = CreateFileW(SelfPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			       FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (f == INVALID_HANDLE_VALUE) {
		err = L"读不了安装程序自己的文件。";
		return false;
	}
	uint64_t total = 0, done = 0;
	for (const PackedFile &pf : g_packed)
		if (only.empty() || pf.name == only)
			total += pf.size;
	std::vector<char> buf(4 << 20);
	bool ok = true;
	for (const PackedFile &pf : g_packed) {
		if (!only.empty() && pf.name != only)
			continue;
		const std::wstring dst = g_unpackDir + L"\\" + pf.name;
		if (!MakeDirs(dst.substr(0, dst.find_last_of(L'\\')))) {
			err = L"建不了临时文件夹：" + g_unpackDir;
			ok = false;
			break;
		}
		HANDLE out = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (out == INVALID_HANDLE_VALUE) {
			err = L"写不了临时文件：" + dst;
			ok = false;
			break;
		}
		LARGE_INTEGER pos;
		pos.QuadPart = (LONGLONG)(g_packBase + pf.offset);
		SetFilePointerEx(f, pos, nullptr, FILE_BEGIN);
		for (uint64_t left = pf.size; left && ok;) {
			const DWORD n = (DWORD)std::min<uint64_t>(left, buf.size());
			DWORD got = 0, put = 0;
			if (!ReadFile(f, buf.data(), n, &got, nullptr) || got != n || !WriteFile(out, buf.data(), n, &put, nullptr) ||
			    put != n) {
				err = L"解压安装文件失败（磁盘满了，或者安装程序不完整）：" + pf.name;
				ok = false;
			}
			left -= n;
			done += n;
			if (progress)
				progress(done, total);
		}
		CloseHandle(out);
		if (!ok)
			break;
	}
	CloseHandle(f);
	return ok;
}

void DeleteTree(const std::wstring &dir)
{
	if (dir.empty() || !IsDir(dir))
		return;
	std::wstring from = dir;
	from.push_back(L'\0'); // SHFileOperation wants a double-null-terminated list
	SHFILEOPSTRUCTW op{};
	op.wFunc = FO_DELETE;
	op.pFrom = from.c_str();
	op.fFlags = FOF_NO_UI;
	SHFileOperationW(&op);
}

std::wstring Trim(std::wstring s)
{
	while (!s.empty() && (s.back() == L'\\' || s.back() == L'/' || s.back() == L' ' || s.back() == L'"'))
		s.pop_back();
	while (!s.empty() && (s.front() == L' ' || s.front() == L'"'))
		s.erase(s.begin());
	return s;
}

std::wstring Lower(std::wstring s)
{
	CharLowerBuffW(s.data(), (DWORD)s.size());
	return s;
}

std::wstring JsonStr(const std::wstring &s)
{
	std::wstring o = L"\"";
	for (wchar_t c : s) {
		switch (c) {
		case L'"': o += L"\\\""; break;
		case L'\\': o += L"\\\\"; break;
		case L'\n': o += L"\\n"; break;
		case L'\r': break;
		case L'\t': o += L"\\t"; break;
		default:
			if (c < 0x20) {
				wchar_t b[8];
				swprintf(b, 8, L"\\u%04x", c);
				o += b;
			} else {
				o += c;
			}
		}
	}
	return o + L"\"";
}

// Hands a JSON message to the UI thread, which posts it to the page.
void PostToPage(const std::wstring &json)
{
	if (g_wnd)
		PostMessageW(g_wnd, WM_APP_POST, 0, (LPARAM) new std::wstring(json));
}

std::wstring RegString(HKEY root, const wchar_t *key, const wchar_t *value, REGSAM view = 0)
{
	wchar_t buf[2048];
	DWORD size = sizeof(buf);
	if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | view, nullptr, buf, &size) != ERROR_SUCCESS)
		return {};
	return buf;
}

std::wstring ReadTextFile(const std::wstring &path)
{
	HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE)
		return {};
	std::string bytes;
	LARGE_INTEGER size{};
	if (GetFileSizeEx(f, &size) && size.QuadPart < (16 << 20)) {
		bytes.resize((size_t)size.QuadPart);
		DWORD read = 0;
		ReadFile(f, bytes.data(), (DWORD)bytes.size(), &read, nullptr);
		bytes.resize(read);
	}
	CloseHandle(f);
	if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE)
		return std::wstring((const wchar_t *)(bytes.data() + 2), (bytes.size() - 2) / 2);
	size_t skip = bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
	// UTF-8 if it decodes cleanly, the ANSI code page (GBK) otherwise.
	UINT cp = CP_UTF8;
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + skip, (int)(bytes.size() - skip), nullptr, 0);
	if (n <= 0 && bytes.size() > skip) {
		cp = CP_ACP;
		n = MultiByteToWideChar(CP_ACP, 0, bytes.data() + skip, (int)(bytes.size() - skip), nullptr, 0);
	}
	std::wstring out(n > 0 ? n : 0, L'\0');
	if (n > 0)
		MultiByteToWideChar(cp, 0, bytes.data() + skip, (int)(bytes.size() - skip), out.data(), n);
	return out;
}

/* ------------------------------------------------------------------------ */
/* environment                                                               */

bool IsPortableObs(const std::wstring &obs)
{
	return IsFile(Join(obs, L"portable_mode.txt")) || IsFile(Join(obs, L"portable_mode"));
}

bool IsObsDir(const std::wstring &d)
{
	return !d.empty() && IsFile(Join(d, L"bin\\64bit\\obs64.exe"));
}

std::wstring FileProductVersion(const std::wstring &path)
{
	DWORD handle = 0;
	const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
	if (!size)
		return {};
	std::vector<BYTE> data(size);
	if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()))
		return {};
	struct LangCp { WORD lang, cp; } *trans = nullptr;
	UINT len = 0;
	if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void **)&trans, &len) && len >= sizeof(LangCp)) {
		wchar_t key[64];
		swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\ProductVersion", trans->lang, trans->cp);
		wchar_t *value = nullptr;
		if (VerQueryValueW(data.data(), key, (void **)&value, &len) && value && *value)
			return value;
	}
	VS_FIXEDFILEINFO *fixed = nullptr;
	if (VerQueryValueW(data.data(), L"\\", (void **)&fixed, &len) && fixed) {
		wchar_t v[64];
		swprintf(v, 64, L"%u.%u.%u", HIWORD(fixed->dwProductVersionMS), LOWORD(fixed->dwProductVersionMS),
			 HIWORD(fixed->dwProductVersionLS));
		return v;
	}
	return {};
}

struct ObsInfo {
	std::wstring path, version, kind;
	bool ok = false;
};

ObsInfo DescribeObs(const std::wstring &dir)
{
	ObsInfo o;
	o.path = dir;
	o.version = FileProductVersion(Join(dir, L"bin\\64bit\\obs64.exe"));
	const int major = _wtoi(o.version.c_str());
	o.ok = major >= 28 || o.version.empty(); // unknown version: let it through, like install.ps1
	const std::wstring low = Lower(dir);
	if (IsPortableObs(dir))
		o.kind = L"便携版";
	else if (low.find(L"steamapps") != std::wstring::npos)
		o.kind = L"Steam 版";
	else
		o.kind = L"安装版";
	return o;
}

std::wstring ObsJson(const ObsInfo &o)
{
	return L"{\"path\":" + JsonStr(o.path) + L",\"version\":" + JsonStr(o.version) + L",\"kind\":" + JsonStr(o.kind) +
	       L",\"ok\":" + (o.ok ? L"true" : L"false") + L"}";
}

// Same places as package\tools\common.ps1 Find-ObsDirs: the registry, uninstall
// entries, the default folder, and every Steam library.
std::vector<std::wstring> FindObsDirs()
{
	std::vector<std::wstring> found;
	auto add = [&](std::wstring d) {
		d = Trim(d);
		if (!IsObsDir(d))
			return;
		wchar_t full[MAX_PATH * 4];
		if (GetFullPathNameW(d.c_str(), (DWORD)std::size(full), full, nullptr))
			d = full;
		for (const auto &f : found)
			if (Lower(f) == Lower(d))
				return;
		found.push_back(d);
	};
	add(RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\OBS Studio", nullptr, RRF_SUBKEY_WOW6464KEY));
	add(RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\OBS Studio", nullptr, RRF_SUBKEY_WOW6432KEY));
	add(RegString(HKEY_CURRENT_USER, L"SOFTWARE\\OBS Studio", nullptr));
	struct Root { HKEY key; REGSAM view; } roots[] = {
		{HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY}, {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY}, {HKEY_CURRENT_USER, 0}};
	for (const Root &r : roots) {
		HKEY uninstall;
		if (RegOpenKeyExW(r.key, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | r.view,
				  &uninstall) != ERROR_SUCCESS)
			continue;
		wchar_t name[256];
		for (DWORD i = 0;; ++i) {
			DWORD len = (DWORD)std::size(name);
			if (RegEnumKeyExW(uninstall, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
				break;
			wchar_t display[512];
			DWORD size = sizeof(display);
			if (RegGetValueW(uninstall, name, L"DisplayName", RRF_RT_REG_SZ, nullptr, display, &size) != ERROR_SUCCESS ||
			    wcsncmp(display, L"OBS Studio", 10) != 0)
				continue;
			wchar_t value[2048];
			size = sizeof(value);
			if (RegGetValueW(uninstall, name, L"InstallLocation", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS)
				add(value);
			size = sizeof(value);
			if (RegGetValueW(uninstall, name, L"UninstallString", RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS) {
				std::wstring u = Trim(value);
				add(u.substr(0, u.find_last_of(L"\\/")));
			}
		}
		RegCloseKey(uninstall);
	}
	wchar_t pf[MAX_PATH];
	if (SHGetSpecialFolderPathW(nullptr, pf, CSIDL_PROGRAM_FILES, FALSE))
		add(Join(pf, L"obs-studio"));

	std::vector<std::wstring> steam;
	std::wstring s = RegString(HKEY_CURRENT_USER, L"SOFTWARE\\Valve\\Steam", L"SteamPath");
	std::replace(s.begin(), s.end(), L'/', L'\\');
	if (!s.empty())
		steam.push_back(s);
	s = RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", RRF_SUBKEY_WOW6432KEY);
	if (!s.empty())
		steam.push_back(s);
	std::vector<std::wstring> libraries = steam;
	for (const auto &root : steam) {
		const std::wstring vdf = ReadTextFile(Join(root, L"steamapps\\libraryfolders.vdf"));
		for (size_t at = vdf.find(L"\"path\""); at != std::wstring::npos; at = vdf.find(L"\"path\"", at + 6)) {
			const size_t a = vdf.find(L'"', at + 6);
			const size_t b = a == std::wstring::npos ? a : vdf.find(L'"', a + 1);
			if (b == std::wstring::npos)
				break;
			std::wstring lib = vdf.substr(a + 1, b - a - 1);
			for (size_t p = lib.find(L"\\\\"); p != std::wstring::npos; p = lib.find(L"\\\\", p + 1))
				lib.erase(p, 1);
			libraries.push_back(lib);
		}
	}
	for (const auto &lib : libraries)
		add(Join(lib, L"steamapps\\common\\OBS Studio"));
	return found;
}

bool ObsRunning()
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return false;
	PROCESSENTRY32W e{sizeof(e)};
	bool running = false;
	for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
		if (_wcsicmp(e.szExeFile, L"obs64.exe") == 0) {
			running = true;
			break;
		}
	CloseHandle(snap);
	return running;
}

struct GpuInfo {
	std::wstring name;
	bool nvidia = false;
	int driverX100 = 0; // NVIDIA driver 621.01 -> 62101
};

// DXGI adapters (no WMI): prefers an NVIDIA one. The NVIDIA driver number is the
// last five digits of the user-mode driver version (32.0.16.2101 -> 621.01).
GpuInfo DetectGpu()
{
	GpuInfo best;
	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
		return best;
	ComPtr<IDXGIAdapter1> adapter;
	for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
		DXGI_ADAPTER_DESC1 d;
		if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
			continue;
		const bool nv = d.VendorId == 0x10DE;
		if (!best.name.empty() && (best.nvidia || !nv))
			continue;
		best.name = d.Description;
		best.nvidia = nv;
		LARGE_INTEGER umd{};
		if (nv && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
			const int third = HIWORD(umd.LowPart), fourth = LOWORD(umd.LowPart);
			best.driverX100 = (third % 10) * 10000 + fourth;
		}
	}
	return best;
}

std::wstring PluginSource() { return Join(g_payload, kPluginFolder); }

std::wstring PayloadProblem()
{
	if (!g_packed.empty() && !g_unpacked)
		return FindPacked(std::wstring(kPluginFolder) + L"\\" + kPluginDll) ? L"" : L"安装程序不完整，请重新下载。";
	if (!IsFile(Join(PluginSource(), kPluginDll)))
		return L"安装包不完整：找不到“复制到OBS文件夹”。请把压缩包完整解压后，再运行安装程序。";
	return {};
}

void SendEnv()
{
	// Any DirectX 11 GPU runs the filter; NVIDIA is recommended. Integrated
	// graphics work but may be slow at 1080p60.
	const GpuInfo gpu = DetectGpu();
	std::wstring gpuLevel = L"ok", gpuText = gpu.name.empty() ? L"未检测到显卡" : gpu.name;
	const std::wstring lowName = Lower(gpu.name);
	if (gpu.name.empty())
		gpuLevel = L"bad";
	else if (!gpu.nvidia && (lowName.find(L"intel") != std::wstring::npos || lowName.find(L"uhd") != std::wstring::npos))
		gpuLevel = L"warn", gpuText += L"（核显能用，建议分析精度选“低”）";
	// Shorten "NVIDIA GeForce RTX 4060 Ti" for the narrow row.
	for (const wchar_t *prefix : {L"NVIDIA GeForce ", L"NVIDIA ", L"AMD Radeon ", L"Intel(R) "})
		if (gpuText.rfind(prefix, 0) == 0) {
			gpuText.erase(0, wcslen(prefix));
			break;
		}

	// The filter's shaders are compiled by D3DCompiler_47 (part of Windows).
	wchar_t sys[MAX_PATH] = {};
	GetSystemDirectoryW(sys, MAX_PATH);
	const bool compiler = IsFile(Join(sys, L"D3DCompiler_47.dll"));
	const std::wstring drvLevel = compiler ? L"ok" : L"bad";
	const std::wstring drvText = compiler ? L"正常" : L"缺少 D3DCompiler_47，请运行 Windows 更新";

	std::wstring obs = L"[";
	for (const auto &d : FindObsDirs()) {
		if (obs.size() > 1)
			obs += L",";
		obs += ObsJson(DescribeObs(d));
	}
	obs += L"]";

	const std::wstring problem = PayloadProblem();
	std::wstring unpackErr;
	if (FindPacked(L"用户协议.txt") && !IsFile(Join(g_payload, L"用户协议.txt")))
		Unpack(L"用户协议.txt", nullptr, unpackErr);
	std::wstring agreement = ReadTextFile(Join(g_payload, L"用户协议.txt"));
	const bool guide = g_packed.empty() ? IsFile(Join(g_payload, L"使用说明.txt")) : FindPacked(L"使用说明.txt") != nullptr;
	Log(L"env: gpu=\"%s\" nvidia=%d d3dcompiler=%d payload=%s obsRunning=%d", gpu.name.c_str(), gpu.nvidia, compiler,
	    problem.empty() ? L"ok" : problem.c_str(), ObsRunning());
	PostToPage(L"{\"type\":\"env\",\"version\":" + JsonStr(kVersion) + L",\"gpu\":{\"level\":" + JsonStr(gpuLevel) +
		   L",\"text\":" + JsonStr(gpuText) + L"},\"driver\":{\"level\":" + JsonStr(drvLevel) + L",\"text\":" +
		   JsonStr(drvText) + L"},\"obs\":" + obs + L",\"obsRunning\":" + (ObsRunning() ? L"true" : L"false") +
		   L",\"payload\":" + (problem.empty() ? L"true" : L"false") + L",\"payloadError\":" + JsonStr(problem) +
		   L",\"agreement\":" + JsonStr(agreement) + L",\"guide\":" + (guide ? L"true" : L"false") + L"}");
}

/* ------------------------------------------------------------------------ */
/* install                                                                   */

struct FileJob {
	std::wstring src, dst;
};

void ListTree(const std::wstring &src, const std::wstring &dst, std::vector<FileJob> &out)
{
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(Join(src, L"*").c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do {
		if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
			continue;
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			ListTree(Join(src, fd.cFileName), Join(dst, fd.cFileName), out);
		else
			out.push_back({Join(src, fd.cFileName), Join(dst, fd.cFileName)});
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

bool MakeDirs(const std::wstring &dir)
{
	if (IsDir(dir))
		return true;
	const int r = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
	return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}

// Copies one file; returns the Win32 error (0 on success).
DWORD CopyOne(const FileJob &j)
{
	const std::wstring dir = j.dst.substr(0, j.dst.find_last_of(L'\\'));
	if (!MakeDirs(dir))
		return GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
	SetFileAttributesW(j.dst.c_str(), FILE_ATTRIBUTE_NORMAL);
	return CopyFileW(j.src.c_str(), j.dst.c_str(), FALSE) ? 0 : GetLastError();
}

bool SameFile(const std::wstring &a, const std::wstring &b)
{
	HANDLE fa = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (fa == INVALID_HANDLE_VALUE)
		return false;
	HANDLE fb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (fb == INVALID_HANDLE_VALUE) {
		CloseHandle(fa);
		return false;
	}
	LARGE_INTEGER sa{}, sb{};
	bool same = GetFileSizeEx(fa, &sa) && GetFileSizeEx(fb, &sb) && sa.QuadPart == sb.QuadPart;
	std::vector<char> ba(1 << 20), bb(1 << 20);
	while (same) {
		DWORD ra = 0, rb = 0;
		if (!ReadFile(fa, ba.data(), (DWORD)ba.size(), &ra, nullptr) || !ReadFile(fb, bb.data(), (DWORD)bb.size(), &rb, nullptr) ||
		    ra != rb) {
			same = false;
			break;
		}
		if (!ra)
			break;
		same = memcmp(ba.data(), bb.data(), ra) == 0;
	}
	CloseHandle(fa);
	CloseHandle(fb);
	return same;
}

std::wstring ErrorText(DWORD e)
{
	wchar_t *msg = nullptr;
	FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0,
		       (LPWSTR)&msg, 0, nullptr);
	std::wstring s = msg ? msg : L"";
	if (msg)
		LocalFree(msg);
	while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.' || s.back() == L'。'))
		s.pop_back();
	wchar_t code[32];
	swprintf(code, 32, L"（错误 %lu）", e);
	return s + code;
}

void Progress(double pct, int step, const std::wstring &text = {})
{
	wchar_t head[96];
	swprintf(head, 96, L"{\"type\":\"progress\",\"pct\":%.1f,\"step\":%d", pct, step);
	PostToPage(std::wstring(head) + (text.empty() ? L"" : L",\"text\":" + JsonStr(text)) + L"}");
}

void Fail(const std::wstring &message)
{
	Log(L"install failed: %s", message.c_str());
	PostToPage(L"{\"type\":\"done\",\"ok\":false,\"message\":" + JsonStr(message) + L"}");
	g_installing = false;
}

// Runs this exe elevated to copy the plugin folder into a protected OBS folder.
// Returns 0 on success, ERROR_CANCELLED when the user said no.
DWORD CopyElevated(const std::wstring &src, const std::wstring &dst)
{
	wchar_t exe[MAX_PATH * 4];
	GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
	const std::wstring args = L"--copy-tree \"" + src + L"\" \"" + dst + L"\"";
	SHELLEXECUTEINFOW sei{sizeof(sei)};
	sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
	sei.hwnd = g_wnd;
	sei.lpVerb = L"runas";
	sei.lpFile = exe;
	sei.lpParameters = args.c_str();
	sei.nShow = SW_HIDE;
	if (!ShellExecuteExW(&sei))
		return GetLastError();
	WaitForSingleObject(sei.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(sei.hProcess, &code);
	CloseHandle(sei.hProcess);
	return code;
}

void Pace(ULONGLONG since, ULONGLONG ms)
{
	// Each step shows for a moment, so the ring and the step list can be read.
	const ULONGLONG spent = GetTickCount64() - since;
	if (spent < ms)
		Sleep((DWORD)(ms - spent));
}

void RunInstall(std::wstring obs)
{
	Log(L"install into \"%s\" from \"%s\"", obs.c_str(), g_payload.c_str());
	ULONGLONG t = GetTickCount64();
	Progress(4, 0);
	const std::wstring problem = PayloadProblem();
	if (!problem.empty())
		return Fail(problem);
	if (!g_packed.empty() && !g_unpacked) {
		// The files are inside the exe: unpack them into a temp folder first
		// (deleted when the installer closes).
		std::wstring err;
		DeleteTree(g_unpackDir);
		ULONGLONG last = 0;
		const bool ok = Unpack({}, [&last](uint64_t done, uint64_t total) {
			if (GetTickCount64() - last > 120 || done == total) {
				last = GetTickCount64();
				Progress(4 + 10.0 * (double)done / (double)(total ? total : 1), 0, L"正在解压安装文件…");
			}
		}, err);
		if (!ok)
			return Fail(err);
		g_unpacked = true;
		Log(L"unpacked %zu files into %s", g_packed.size(), g_unpackDir.c_str());
	}
	if (!IsObsDir(obs))
		return Fail(L"选择的文件夹里没有 OBS（bin\\64bit\\obs64.exe），请返回重新选择。");
	std::vector<FileJob> pluginFiles;
	ListTree(PluginSource(), obs, pluginFiles);
	if (pluginFiles.empty())
		return Fail(L"“复制到OBS文件夹”是空的，安装包不完整。");
	Progress(16, 0);
	Pace(t, 700);

	// 1. plugin -> OBS folder (Program Files needs elevation; Steam usually not)
	t = GetTickCount64();
	Progress(22, 1);
	bool needElevation = false;
	for (size_t i = 0; i < pluginFiles.size(); ++i) {
		const DWORD e = CopyOne(pluginFiles[i]);
		if (e == ERROR_ACCESS_DENIED || e == ERROR_PRIVILEGE_NOT_HELD) {
			needElevation = true;
			break;
		}
		if (e == ERROR_SHARING_VIOLATION || e == ERROR_USER_MAPPED_FILE)
			return Fail(L"插件文件正被占用，请完全关闭 OBS（包括托盘图标）后重试。\n" + ErrorText(e));
		if (e)
			return Fail(L"复制插件文件失败：" + pluginFiles[i].dst + L"\n" + ErrorText(e));
		const std::wstring name = pluginFiles[i].src.substr(pluginFiles[i].src.find_last_of(L'\\') + 1);
		Progress(22 + 58.0 * (i + 1) / pluginFiles.size(), 1, L"正在复制插件文件：" + name);
	}
	if (needElevation) {
		Log(L"plugin folder needs elevation");
		Progress(40, 1, L"写入 OBS 文件夹需要管理员权限，请在弹出的窗口里点“是”…");
		const DWORD e = CopyElevated(PluginSource(), obs);
		Log(L"elevated copy returned %lu", e);
		if (e == ERROR_CANCELLED)
			return Fail(L"没有获得管理员权限，插件没有装进 OBS 文件夹。\n请重试，在弹出的窗口里点“是”。");
		if (e)
			return Fail(L"以管理员身份复制插件失败（代码 " + std::to_wstring(e) + L"）。\n请确认 OBS 已完全关闭后重试。");
	}
	Progress(80, 1);
	Pace(t, 1000);

	// 2. verify every file
	t = GetTickCount64();
	size_t checked = 0;
	const size_t total = pluginFiles.size();
	for (const FileJob &j : pluginFiles) {
		++checked;
		Progress(80 + 19.0 * checked / total, 2);
		if (!SameFile(j.src, j.dst))
			return Fail(L"文件校验不一致：" + j.dst + L"\n请关闭杀毒软件的拦截或重新解压安装包后重试。");
	}
	Pace(t, 800);
	const ObsInfo info = DescribeObs(obs);
	Log(L"install ok: %zu files, OBS %s", total, info.version.c_str());
	PostToPage(L"{\"type\":\"done\",\"ok\":true,\"files\":" + std::to_wstring(total) + L",\"obsVersion\":" +
		   JsonStr(info.version.empty() ? L"" : info.version) + L",\"obs\":" + JsonStr(obs) + L"}");
	g_installing = false;
}

// 系统画不了圆角时（Windows 10），把窗口裁成圆角矩形（半径和 Windows 11 一样 8px，跟着 DPI 缩放）
bool g_regionCorners = false;
void ApplyCornerRegion()
{
	if (!g_regionCorners || !g_wnd)
		return;
	RECT rc;
	GetWindowRect(g_wnd, &rc);
	UINT dpi = 96;
	using DpiFn = UINT(WINAPI *)(HWND);
	if (auto get = (DpiFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"))
		dpi = get(g_wnd);
	const int d = MulDiv(16, (int)dpi, 96);
	SetWindowRgn(g_wnd, CreateRoundRectRgn(0, 0, rc.right - rc.left + 1, rc.bottom - rc.top + 1, d, d), TRUE);
}

std::wstring g_lastObs;

void StartInstall(const std::wstring &obs)
{
	if (g_installing)
		return;
	if (ObsRunning()) {
		PostToPage(L"{\"type\":\"needClose\",\"obs\":" + JsonStr(obs) + L"}");
		return;
	}
	g_installing = true;
	g_lastObs = obs;
	if (g_worker.joinable())
		g_worker.join();
	PostToPage(L"{\"type\":\"started\",\"obs\":" + JsonStr(obs) + L"}");
	g_worker = std::thread(RunInstall, obs);
}

/* ------------------------------------------------------------------------ */
/* page commands                                                             */

void Browse()
{
	ComPtr<IFileOpenDialog> dlg;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
		return;
	DWORD opts = 0;
	dlg->GetOptions(&opts);
	dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
	dlg->SetTitle(L"选择 OBS 的安装文件夹（里面有 bin、data、obs-plugins）");
	if (FAILED(dlg->Show(g_wnd)))
		return;
	ComPtr<IShellItem> item;
	PWSTR path = nullptr;
	if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
		return;
	std::wstring dir = path;
	CoTaskMemFree(path);
	// Accept bin or bin\64bit too.
	std::wstring probe = Trim(dir);
	for (int up = 0; up < 3 && !IsObsDir(probe); ++up) {
		const size_t cut = probe.find_last_of(L'\\');
		if (cut == std::wstring::npos)
			break;
		probe = probe.substr(0, cut);
	}
	if (IsObsDir(probe))
		PostToPage(L"{\"type\":\"obsAdded\",\"obs\":" + ObsJson(DescribeObs(probe)) + L"}");
	else
		PostToPage(L"{\"type\":\"obsInvalid\",\"path\":" + JsonStr(dir) + L"}");
}

void CopyToClipboard(const std::wstring &text)
{
	if (!OpenClipboard(g_wnd))
		return;
	EmptyClipboard();
	const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
	if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
		memcpy(GlobalLock(mem), text.c_str(), bytes);
		GlobalUnlock(mem);
		if (!SetClipboardData(CF_UNICODETEXT, mem))
			GlobalFree(mem);
	}
	CloseClipboard();
}

void Finish(bool openObs)
{
	if (openObs && !g_lastObs.empty()) {
		const std::wstring dir = Join(g_lastObs, L"bin\\64bit");
		const std::wstring exe = Join(dir, L"obs64.exe");
		ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
	}
	DestroyWindow(g_wnd);
}

void OnPageMessage(const std::wstring &msg)
{
	std::vector<std::wstring> a;
	size_t start = 0;
	for (size_t tab; (tab = msg.find(L'\t', start)) != std::wstring::npos; start = tab + 1)
		a.push_back(msg.substr(start, tab - start));
	a.push_back(msg.substr(start));
	const std::wstring &cmd = a[0];
	if (cmd == L"drag") {
		ReleaseCapture();
		SendMessageW(g_wnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
	} else if (cmd == L"min") {
		ShowWindow(g_wnd, SW_MINIMIZE);
	} else if (cmd == L"close") {
		PostMessageW(g_wnd, WM_CLOSE, 0, 0);
	} else if (cmd == L"ready" || cmd == L"recheck") {
		SendEnv();
		if (cmd == L"ready" && !g_autoObs.empty())
			SetTimer(g_wnd, 1, 2500, nullptr);
	} else if (cmd == L"browse") {
		Browse();
	} else if (cmd == L"install" && a.size() > 1 && !a[1].empty() && a[1] != L"null") {
		StartInstall(a[1]);
	} else if (cmd == L"copy" && a.size() > 1) {
		CopyToClipboard(a[1]);
	} else if (cmd == L"guide") {
		std::wstring err;
		if (FindPacked(L"使用说明.txt") && !IsFile(Join(g_payload, L"使用说明.txt")))
			Unpack(L"使用说明.txt", nullptr, err);
		ShellExecuteW(g_wnd, L"open", Join(g_payload, L"使用说明.txt").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	} else if (cmd == L"finish") {
		Finish(a.size() > 1 && a[1] == L"1");
	}
}

/* ------------------------------------------------------------------------ */
/* embedded UI                                                               */

struct UiFile {
	const wchar_t *path;
	int id;
	const wchar_t *mime;
};
const UiFile kUiFiles[] = {
	{L"index.html", IDR_UI_INDEX, L"text/html; charset=utf-8"},
	{L"app.js", IDR_UI_APP, L"text/javascript; charset=utf-8"},
	{L"assets/logo-xcc-240.png", IDR_UI_XCC_240, L"image/png"},
	{L"assets/logo-xcc-480.png", IDR_UI_XCC_480, L"image/png"},
	{L"assets/logo-xcc-180.png", IDR_UI_XCCDONE_180, L"image/png"},
	{L"assets/logo-xcc-360.png", IDR_UI_XCCDONE_360, L"image/png"},
};

HRESULT ServeResource(ICoreWebView2WebResourceRequestedEventArgs *args)
{
	ComPtr<ICoreWebView2WebResourceRequest> req;
	args->get_Request(&req);
	LPWSTR uri = nullptr;
	req->get_Uri(&uri);
	std::wstring path = uri ? uri + wcslen(kHost) : L"";
	CoTaskMemFree(uri);
	path = path.substr(0, path.find_first_of(L"?#"));
	if (path.empty())
		path = L"index.html";
	for (const UiFile &f : kUiFiles) {
		if (path != f.path)
			continue;
		HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(f.id), RT_RCDATA);
		HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
		if (!data)
			break;
		ComPtr<IStream> stream;
		stream.Attach(SHCreateMemStream((const BYTE *)LockResource(data), SizeofResource(nullptr, res)));
		ComPtr<ICoreWebView2WebResourceResponse> resp;
		const std::wstring headers = std::wstring(L"Content-Type: ") + f.mime + L"\r\nCache-Control: no-store";
		g_env->CreateWebResourceResponse(stream.Get(), 200, L"OK", headers.c_str(), &resp);
		return args->put_Response(resp.Get());
	}
	ComPtr<ICoreWebView2WebResourceResponse> resp;
	g_env->CreateWebResourceResponse(nullptr, 404, L"Not Found", L"", &resp);
	return args->put_Response(resp.Get());
}

void ResizeWebView()
{
	if (!g_controller)
		return;
	RECT rc;
	GetClientRect(g_wnd, &rc);
	g_controller->put_Bounds(rc);
}

void OnWebViewMissing(HRESULT hr)
{
	Log(L"WebView2 environment failed: 0x%08lx", (unsigned long)hr);
	if (MessageBoxW(g_wnd,
			L"这台电脑缺少 Microsoft Edge WebView2 运行时，安装界面无法显示。\n\n"
			L"Windows 11 自带它；Windows 10 可以从微软官网免费安装（约 2 MB）。\n"
			L"是否现在打开微软的下载页面？装好以后重新运行本安装程序即可。",
			kTitle, MB_ICONINFORMATION | MB_YESNO) == IDYES)
		ShellExecuteW(nullptr, L"open", L"https://go.microsoft.com/fwlink/p/?LinkId=2124703", nullptr, nullptr, SW_SHOWNORMAL);
	DestroyWindow(g_wnd);
}

void CreateWebView()
{
	wchar_t local[MAX_PATH];
	std::wstring dataDir;
	if (SHGetSpecialFolderPathW(nullptr, local, CSIDL_LOCAL_APPDATA, TRUE))
		dataDir = Join(local, L"相处OBS实时动态模糊-Setup\\WebView2");
	const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
		nullptr, dataDir.empty() ? nullptr : dataDir.c_str(), nullptr,
		Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT result, ICoreWebView2Environment *env) {
			if (FAILED(result) || !env) {
				OnWebViewMissing(result);
				return S_OK;
			}
			g_env = env;
			return env->CreateCoreWebView2Controller(
				g_wnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
					       [](HRESULT result, ICoreWebView2Controller *controller) {
						       if (FAILED(result) || !controller) {
							       OnWebViewMissing(result);
							       return S_OK;
						       }
						       g_controller = controller;
						       g_controller->get_CoreWebView2(&g_web);
						       ComPtr<ICoreWebView2Controller2> c2;
						       if (SUCCEEDED(g_controller.As(&c2)))
							       c2->put_DefaultBackgroundColor({255, 0xFB, 0xE3, 0xF1});
						       ComPtr<ICoreWebView2Settings> settings;
						       g_web->get_Settings(&settings);
						       settings->put_AreDefaultContextMenusEnabled(FALSE);
						       settings->put_IsStatusBarEnabled(FALSE);
						       settings->put_IsZoomControlEnabled(FALSE);
						       settings->put_AreDevToolsEnabled(GetEnvironmentVariableW(L"SL_SETUP_DEVTOOLS", nullptr, 0) > 0);
						       ComPtr<ICoreWebView2Settings3> s3;
						       if (SUCCEEDED(settings.As(&s3)))
							       s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
						       const std::wstring filter = std::wstring(kHost) + L"*";
						       g_web->AddWebResourceRequestedFilter(filter.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
						       g_web->add_WebResourceRequested(
							       Callback<ICoreWebView2WebResourceRequestedEventHandler>(
								       [](ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *args) {
									       return ServeResource(args);
								       })
								       .Get(),
							       nullptr);
						       g_web->add_WebMessageReceived(
							       Callback<ICoreWebView2WebMessageReceivedEventHandler>(
								       [](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) {
									       LPWSTR text = nullptr;
									       if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) {
										       OnPageMessage(text);
										       CoTaskMemFree(text);
									       }
									       return S_OK;
								       })
								       .Get(),
							       nullptr);
						       // Links never open inside the installer.
						       g_web->add_NewWindowRequested(
							       Callback<ICoreWebView2NewWindowRequestedEventHandler>(
								       [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) {
									       args->put_Handled(TRUE);
									       return S_OK;
								       })
								       .Get(),
							       nullptr);
						       ResizeWebView();
						       const std::wstring start = std::wstring(kHost) + L"index.html";
						       g_web->Navigate(start.c_str());
						       return S_OK;
					       })
					       .Get());
		}).Get());
	if (FAILED(hr))
		OnWebViewMissing(hr);
}

/* ------------------------------------------------------------------------ */
/* window                                                                    */

LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_NCCALCSIZE:
		if (wp)
			return 0; // the whole window is client area; DWM still draws the shadow and corners
		break;
	case WM_NCHITTEST:
		return HTCLIENT; // no frame to hit; the page asks for a drag through "drag"
	case WM_SIZE:
		ApplyCornerRegion();
		ResizeWebView();
		return 0;
	case WM_TIMER:
		KillTimer(wnd, wp);
		if (g_waitPid && g_waitTicks++ < 300) { // 等 OBS 完全退出（最多 5 分钟）
			HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, g_waitPid);
			const bool alive = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
			if (h)
				CloseHandle(h);
			if (alive) {
				SetTimer(wnd, 1, 1000, nullptr);
				return 0;
			}
		}
		StartInstall(g_autoObs);
		return 0;
	case WM_DPICHANGED: {
		const RECT *r = (const RECT *)lp;
		SetWindowPos(wnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
		return 0;
	}
	case WM_APP_POST: {
		std::wstring *json = (std::wstring *)lp;
		if (g_web)
			g_web->PostWebMessageAsJson(json->c_str());
		delete json;
		return 0;
	}
	case WM_CLOSE:
		if (g_installing) {
			MessageBoxW(wnd, L"正在安装，请等安装完成后再关闭。", kTitle, MB_ICONINFORMATION);
			return 0;
		}
		DestroyWindow(wnd);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(wnd, msg, wp, lp);
}

int CopyTreeMode(const std::wstring &src, const std::wstring &dst)
{
	std::vector<FileJob> files;
	ListTree(src, dst, files);
	if (files.empty())
		return 2;
	for (const FileJob &j : files)
		if (DWORD e = CopyOne(j))
			return (int)e;
	return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (int i = 1; i < argc; ++i) {
		if (!wcscmp(argv[i], L"--copy-tree") && i + 2 < argc)
			return CopyTreeMode(Trim(argv[i + 1]), Trim(argv[i + 2]));
		if (!wcscmp(argv[i], L"--payload") && i + 1 < argc)
			g_payload = Trim(argv[++i]);
		else if (!wcscmp(argv[i], L"--auto-install") && i + 1 < argc)
			g_autoObs = Trim(argv[++i]);
		else if (!wcscmp(argv[i], L"--wait-pid") && i + 1 < argc)
			g_waitPid = (DWORD)wcstoul(argv[++i], nullptr, 10);
	}
	LocalFree(argv);
	if (g_payload.empty()) {
		LoadPackIndex();
		if (!g_packed.empty()) {
			wchar_t tmp[MAX_PATH];
			GetTempPathW((DWORD)std::size(tmp), tmp);
			g_unpackDir = Join(tmp, L"相处OBS实时动态模糊-Setup-" + std::to_wstring(GetCurrentProcessId()));
			g_payload = g_unpackDir;
		} else {
			g_payload = ExeDir();
		}
	}

	wchar_t temp[MAX_PATH];
	if (GetTempPathW((DWORD)std::size(temp), temp))
		_wfopen_s(&g_log, Join(temp, L"相处OBS实时动态模糊-Setup.log").c_str(), L"w, ccs=UTF-8");
	Log(L"相处OBS实时动态模糊 setup %s, payload \"%s\"", kVersion, g_payload.c_str());

	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	WNDCLASSEXW wc{sizeof(wc)};
	wc.lpfnWndProc = WndProc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
	wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
				       GetSystemMetrics(SM_CYSMICON), 0);
	wc.hbrBackground = CreateSolidBrush(RGB(0x17, 0x12, 0x2B));
	wc.lpszClassName = L"XccObsMotionBlurSetup";
	RegisterClassExW(&wc);

	// Centred on the monitor under the cursor, sized for its DPI.
	POINT pt;
	GetCursorPos(&pt);
	HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
	MONITORINFO mi{sizeof(mi)};
	GetMonitorInfoW(mon, &mi);
	UINT dpiX = 96, dpiY = 96;
	using GetDpiFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
	if (HMODULE shcore = LoadLibraryW(L"shcore.dll"))
		if (auto get = (GetDpiFn)GetProcAddress(shcore, "GetDpiForMonitor"))
			get(mon, 0, &dpiX, &dpiY);
	const int w = MulDiv(kWidth, dpiX, 96), h = MulDiv(kHeight, dpiY, 96);
	const RECT &wa = mi.rcWork;
	g_wnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, kTitle,
				WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
				wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h, nullptr,
				nullptr, inst, nullptr);
	const MARGINS shadow{0, 0, 0, 1};
	DwmExtendFrameIntoClientArea(g_wnd, &shadow);
	// 圆角：Windows 11 由系统画（边缘平滑、带阴影）。系统不支持（Windows 10）时，用窗口区域把四个角裁圆。
	// XCC_SETUP_SQUARE_TEST=1：假装系统不支持，用来测试裁圆角这条路。
	const DWORD round = 2; // DWMWCP_ROUND
	const bool squareTest = GetEnvironmentVariableW(L"XCC_SETUP_SQUARE_TEST", nullptr, 0) != 0;
	g_regionCorners = squareTest || FAILED(DwmSetWindowAttribute(g_wnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round)));
	ApplyCornerRegion();
	SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
	ShowWindow(g_wnd, show);
	UpdateWindow(g_wnd);
	CreateWebView();

	MSG m;
	while (GetMessageW(&m, nullptr, 0, 0)) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	if (g_worker.joinable())
		g_worker.join();
	g_controller.Reset();
	g_web.Reset();
	g_env.Reset();
	CoUninitialize();
	DeleteTree(g_unpackDir); // the unpacked temp copy of the payload
	if (g_log)
		fclose(g_log);
	return 0;
}
