#pragma once
// 授权接口定义（开源版由 xcc-license-open.cpp 实现，恒为已授权，不联网）。
//
// 在线验证：每次启动都要先连服务器验证通过，插件才能用；之后后台线程每小时再问一次。
// 服务器的每个回答都用它的 ECDSA P-256 私钥签名，并带上这次请求的随机数（nonce），
// 所以回答既伪造不了，也不能拿旧的回答重放。卡密被拒（到期、停用…）时 Licensed()
// 立刻变成 false。一次成功的验证管 1 小时 10 分钟：这期间网络波动、连不上服务器都照常
// 可用（每 2 分钟重试）；超过了还没连上才失效，之后每 10 秒重试，连上就自动恢复。
//
// 卡密用 Windows DPAPI 加密后存在 Config::storeDir 里（只有当前 Windows 用户能解开）。

#include <cstdint>
#include <string>

namespace xcclic {

enum class State {
	NoKey,    // 还没输入卡密
	Checking, // 刚启动 / 刚输入新卡密，第一次验证还没回来
	Active,   // 服务器最近 1 小时 10 分钟内确认过卡密有效
	Offline,  // 连不上服务器或回答不对，每 10 秒自动重试
	Rejected, // 服务器拒绝了卡密（原因见 Status::reason）
};

struct Config {
	std::string product;                // "xcc" / "lumina"（要和服务器一致）
	std::wstring url;                   // https://<域名>/api/v1/verify（主服务器）
	// 备用服务器：主服务器连不上时按顺序换着试，多个用空格或 | 隔开。地址里写的是 IP 时，在后面加
	// "#域名"（例如 https://1.2.3.4/api/v1/verify#auth.example.com）：请求带上这个域名，服务器证书
	// 也必须是这个域名的——DNS 出问题时也能直接连到服务器，卡密照样只在加密连接里发给真服务器。
	// 服务器的回答都带签名，备用服务器和主服务器用同一把私钥，所以换到哪台都一样可信。
	std::wstring fallbacks;
	const uint8_t *publicKey = nullptr; // 64 字节：P-256 公钥 X 再 Y（xcc-license-pubkey.h）
	std::wstring storeDir;              // license-<产品>.bin 存放的文件夹（不存在会自动建）
	std::string version;                // 插件版本号，后台里能看到
	void (*log)(const char *line) = nullptr;
	bool contentKey = false;            // 要服务器下发加密文件（着色器）的钥匙，用 DecryptAsset() 解
	// 钥匙的版本（就是这一版插件的版本号，比如 "0.2.3"；和打包时 encrypt-asset --key-version 一样）。
	// 每个版本一把钥匙：从旧版里抠出来的钥匙打不开新版。空 = 旧的统一钥匙（0.2.2 / 0.2.6 及以前）。
	std::string contentKeyVersion;
	bool checkUpdates = false;          // 插件用：验证通过后顺便看看有没有新版本（见下面的“自动更新”）
	const uint8_t *releaseKey = nullptr; // 64 字节：发布钥匙的公钥（sl-release-pubkey.h）。新版本必须用它签过名
	                                     // ——它的私钥不在服务器上，所以服务器被黑也推不了假安装包
};

struct Status {
	State state = State::NoKey;
	std::string reason;      // Rejected 时是服务器给的原因：invalid_key 卡密无效、expired 到期、
	                         // revoked 停用、machine_limit 电脑数已满、wrong_product 产品不对；
	                         // Offline 时是简短的技术原因
	std::string keyHint;     // 已保存卡密的缩写 "ABCDE-…-VWXYZ"，没有就是 ""
	int64_t expires = 0;     // 到期时间（unix 秒），0 = 永久或未知
	int64_t serverTime = 0;  // 服务器最后一次回答的时间（unix 秒）
	bool busy = false;       // 正在验证
	std::string submitError; // 上一次 SubmitKey() 被拒的原因（成功或没有就是 ""）
	uint64_t generation = 0; // 上面任何一项变了，这个数就会变
};

void Start(const Config &cfg);
void Stop(); // 等线程结束；正在进行的请求会被中断

bool Licensed(); // 很快，任何线程都能调（包括渲染线程）
Status GetStatus();

// 用这个卡密去服务器验证；只有服务器接受了才会替换掉已保存的卡密。
void SubmitKey(const std::string &key);
// 立刻重新验证已保存的卡密（“重新验证”按钮）。
void Recheck();

std::string MachineShort(); // 开源版返回空字符串

// ---- 自动更新（服务器后台「版本发布」） -----------------------------------------
// Config::checkUpdates = true 时，每次验证通过后（最多每小时一次）问服务器有没有新版本。服务器的回答
// 用私钥签过名（版本号、大小、SHA-256、更新说明），下载完核对 SHA-256，对不上就丢掉——别人换不了安装包。
// 下载好的新版本在 Stop()（关闭 OBS）时自动打开安装程序：它等 OBS 完全退出后装到同一个 OBS 里。
enum class UpdateStage {
	None,        // 没有新版本
	Available,   // 有新版本，还没下载
	Downloading, // 正在下载
	Ready,       // 下载好、核对过了；关闭 OBS 后自动安装
	Failed,      // 下载失败（可以重试）
};
struct UpdateStatus {
	UpdateStage stage = UpdateStage::None;
	std::string version;     // 新版本号
	std::string notes;       // 更新说明（UTF-8）
	uint64_t size = 0;       // 安装包大小（字节）
	uint64_t done = 0;       // 已经下载了多少
	std::string error;       // Failed 时的原因
	bool launched = false;   // 安装程序已经打开了（在等 OBS 关闭）
	uint64_t generation = 0; // 上面任何一项变了，这个数就会变
};
UpdateStatus GetUpdate();
void DownloadUpdate();   // Available / Failed 时开始（重新）下载，断了会接着下
void InstallUpdateNow(); // Ready 时：现在就打开安装程序（它会等 OBS 关掉再装）

// 加密的插件文件（着色器）：文件是 server.py encrypt-asset 生成的 SLENC1 格式，
// 钥匙只有验证通过后服务器才会下发（Config::contentKey = true 时才会要），只存在内存里。
bool HasContentKey();
// 解开 path 这个加密文件放进 out；还没拿到钥匙、文件不对或者被改过，返回 false。
bool DecryptAsset(const std::wstring &path, std::string &out);
// 同上，只是加密数据已经在内存里（比如编译进程序里的 SLENC1 数据）。
bool DecryptBytes(const uint8_t *data, size_t len, std::string &out);

// 用服务器下发的钥匙对 msg 算一个 32 字节的证明（HMAC-SHA256）。两端（插件和
// Dlss5LiveHost）各自拿着同一把钥匙，对同一个 msg 能算出同样的结果，用来互相确认
// 对方真的通过了验证。还没拿到钥匙就返回 false。
bool ContentTag(const uint8_t *msg, size_t len, uint8_t out[32]);

} // namespace xcclic
