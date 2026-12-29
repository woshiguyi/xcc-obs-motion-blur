// 相处 开源版：卡密验证已去除。
//
// 收费版的 xcclic 模块（在线验证、服务器下发着色器钥匙、自动更新）在开源版里换成这个文件：
// 接口和 xcc-license.h 完全一样，所以界面代码一行不用改；但这里永远是"已授权 · 永久"，
// 不联网、不读机器码、不检查更新、不下载任何东西。着色器直接读明文 flow-blur.effect。

#include "xcc-license.h"

namespace xcclic {

void Start(const Config &) {}
void Stop() {}

bool Licensed()
{
	return true;
}

Status GetStatus()
{
	Status s;
	s.state = State::Active;
	s.expires = 0; // 0 = 永久，界面上显示 License.Permanent（开源免费版）
	s.generation = 1;
	return s;
}

void SubmitKey(const std::string &) {}
void Recheck() {}

std::string MachineShort()
{
	return {};
}

UpdateStatus GetUpdate()
{
	return {}; // 永远"没有新版本"，更新卡片不显示
}
void DownloadUpdate() {}
void InstallUpdateNow() {}

// 开源版没有加密文件，下面这些不会被用到
bool HasContentKey()
{
	return false;
}
bool DecryptAsset(const std::wstring &, std::string &)
{
	return false;
}
bool DecryptBytes(const uint8_t *, size_t, std::string &)
{
	return false;
}
bool ContentTag(const uint8_t *, size_t, uint8_t[32])
{
	return false;
}

} // namespace xcclic
