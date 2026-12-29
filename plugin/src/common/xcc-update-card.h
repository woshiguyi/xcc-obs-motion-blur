#pragma once
// 插件面板里的「新版本」小卡片（相处 / SL LUMINA 共用，样式跟状态卡片一样）。
// 只负责画和算按钮位置；点击由面板自己处理（DownloadUpdate / InstallUpdateNow）。
// 不用信号槽（Qt DLL 是延迟加载的，见 xcc-ui.cpp 开头的说明）。

#include "xcc-license.h"

#include <QFont>
#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QString>

#include <algorithm>
#include <cmath>

namespace slupd {

constexpr qreal kHeight = 60;

inline bool Visible(const xcclic::UpdateStatus &u)
{
	return u.stage != xcclic::UpdateStage::None;
}

inline QFont Font(qreal px, int weight)
{
	QFont f;
	f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Microsoft YaHei")});
	f.setPixelSize(qRound(px));
	f.setWeight(QFont::Weight(weight));
	f.setHintingPreference(QFont::PreferNoHinting);
	return f;
}

inline QColor A(int r, int g, int b, double a)
{
	return QColor(r, g, b, (int)std::lround(std::clamp(a, 0.0, 1.0) * 255));
}

inline QString Mb(uint64_t bytes)
{
	return QString::number(bytes / 1048576.0, 'f', bytes < 10 * 1048576ull ? 1 : 0) + QStringLiteral(" MB");
}

// 按钮上的字；空 = 这时候没有按钮
inline QString ButtonText(const xcclic::UpdateStatus &u)
{
	switch (u.stage) {
	case xcclic::UpdateStage::Available: return QStringLiteral("更新");
	case xcclic::UpdateStage::Failed: return QStringLiteral("重试");
	case xcclic::UpdateStage::Ready: return u.launched ? QString() : QStringLiteral("现在安装");
	default: return QString();
	}
}

inline QRectF ButtonRect(const QRectF &card, const xcclic::UpdateStatus &u)
{
	const QString text = ButtonText(u);
	if (text.isEmpty())
		return QRectF();
	const qreal w = QFontMetricsF(Font(12.5, 700)).horizontalAdvance(text) + 32;
	return QRectF(card.right() - 14 - w, card.center().y() - 14, w, 28);
}

inline QString Title(const xcclic::UpdateStatus &u)
{
	const QString v = QString::fromUtf8(u.version.c_str());
	switch (u.stage) {
	case xcclic::UpdateStage::Available: return QStringLiteral("有新版本 v%1").arg(v);
	case xcclic::UpdateStage::Downloading: {
		const int pct = u.size ? (int)std::min<uint64_t>(100, u.done * 100 / u.size) : 0;
		return QStringLiteral("正在下载新版本 v%1　%2%").arg(v).arg(pct);
	}
	case xcclic::UpdateStage::Ready:
		return u.launched ? QStringLiteral("安装程序已打开：关闭 OBS 后自动安装 v%1").arg(v)
				  : QStringLiteral("新版本 v%1 已下载好").arg(v);
	case xcclic::UpdateStage::Failed: return QStringLiteral("新版本 v%1 下载失败").arg(v);
	default: return QString();
	}
}

inline QString Line(const xcclic::UpdateStatus &u, const char *currentVersion)
{
	switch (u.stage) {
	case xcclic::UpdateStage::Available: {
		QString notes = QString::fromUtf8(u.notes.c_str()).simplified();
		const QString head = QStringLiteral("当前 v%1 · %2").arg(QString::fromUtf8(currentVersion)).arg(Mb(u.size));
		return notes.isEmpty() ? head + QStringLiteral(" · 点「更新」后台下载，关闭 OBS 后自动安装") : head + QStringLiteral(" · ") + notes;
	}
	case xcclic::UpdateStage::Downloading:
		return QStringLiteral("%1 / %2 · 可以照常直播，下载完会自动核对安装包").arg(Mb(u.done)).arg(Mb(u.size));
	case xcclic::UpdateStage::Ready:
		return u.launched ? QStringLiteral("关掉 OBS 就开始安装，装完重新打开 OBS 即可")
				  : QStringLiteral("关闭 OBS 后会自动安装；不想等可以点「现在安装」（会等 OBS 关掉再装）");
	case xcclic::UpdateStage::Failed: return QString::fromUtf8(u.error.c_str());
	default: return QString();
	}
}

inline void Draw(QPainter &p, const QRectF &r, const xcclic::UpdateStatus &u, double t, bool hot, bool down,
		 const char *currentVersion)
{
	QPainterPath shape;
	shape.addRoundedRect(r, 10, 10);
	p.fillPath(shape, QColor("#26202a"));
	p.save();
	p.setClipPath(shape);
	QLinearGradient top(0, r.top(), 0, r.top() + 24);
	top.setColorAt(0, A(255, 255, 255, 0.05));
	top.setColorAt(1, A(255, 255, 255, 0));
	p.fillRect(r, top);
	const bool bad = u.stage == xcclic::UpdateStage::Failed;
	const qreal flow = std::fmod(t / 3.0, 1.0) * r.height() * 2;
	QLinearGradient bar(0, r.top() - flow, 0, r.top() - flow + r.height() * 2);
	bar.setSpread(QGradient::RepeatSpread);
	bar.setColorAt(0, QColor("#ff5fa2"));
	bar.setColorAt(0.5, bad ? QColor("#f5a524") : QColor("#7fd8ff"));
	bar.setColorAt(1, QColor("#ff5fa2"));
	p.fillRect(QRectF(r.left(), r.top(), 4, r.height()), bar);
	QRadialGradient glow(QPointF(r.right(), r.top()), r.width() * 0.5);
	glow.setColorAt(0, A(255, 95, 162, 0.14));
	glow.setColorAt(1, A(255, 95, 162, 0));
	p.fillRect(r, glow);
	// 下载进度：卡片底部一条细线，粉 → 冰蓝
	if (u.stage == xcclic::UpdateStage::Downloading || u.stage == xcclic::UpdateStage::Ready) {
		const double k = u.stage == xcclic::UpdateStage::Ready || !u.size ? 1.0 : std::min(1.0, (double)u.done / (double)u.size);
		const QRectF track(r.left() + 4, r.bottom() - 3, r.width() - 4, 3);
		p.fillRect(track, A(255, 255, 255, 0.06));
		QLinearGradient fill(track.left(), 0, track.right(), 0);
		fill.setColorAt(0, QColor("#ff5fa2"));
		fill.setColorAt(1, QColor("#7fd8ff"));
		p.fillRect(QRectF(track.left(), track.top(), track.width() * k, track.height()), fill);
	}
	p.restore();

	const QRectF button = ButtonRect(r, u);
	const qreal textRight = (button.isNull() ? r.right() - 14 : button.left() - 12);
	// 呼吸的小星星
	const double breathe = 0.6 + 0.4 * std::sin(t * 2.4);
	p.setFont(Font(15, 700));
	p.setPen(bad ? A(245, 165, 36, breathe) : A(255, 120, 180, breathe));
	p.drawText(QRectF(r.left() + 14, r.top() + 10, 18, 20), Qt::AlignCenter, QStringLiteral("✦"));
	const qreal x = r.left() + 38;
	const qreal w = std::max<qreal>(40, textRight - x);
	p.setFont(Font(13, 700));
	p.setPen(QColor("#ffffff"));
	const QFontMetricsF fmTitle(Font(13, 700));
	p.drawText(QRectF(x, r.top() + 10, w, 20), Qt::AlignLeft | Qt::AlignVCenter,
		   fmTitle.elidedText(Title(u), Qt::ElideRight, w));
	p.setFont(Font(11.5, 400));
	p.setPen(bad ? QColor("#f5c56b") : QColor("#b8aebd"));
	const QFontMetricsF fmLine(Font(11.5, 400));
	p.drawText(QRectF(x, r.top() + 31, w, 18), Qt::AlignLeft | Qt::AlignVCenter,
		   fmLine.elidedText(Line(u, currentVersion), Qt::ElideRight, w));

	if (!button.isNull()) {
		QLinearGradient g(button.topLeft(), button.topRight());
		g.setColorAt(0, down ? QColor("#e04a8c") : hot ? QColor("#ff77b2") : QColor("#ff5fa2"));
		g.setColorAt(1, down ? QColor("#b8387a") : hot ? QColor("#e0559a") : QColor("#d9468c"));
		p.setPen(Qt::NoPen);
		p.setBrush(g);
		p.drawRoundedRect(button, 5, 5);
		p.setFont(Font(12.5, 700));
		p.setPen(Qt::white);
		p.drawText(button, Qt::AlignCenter, ButtonText(u));
	}
}

// 点了按钮：下载 / 重试 / 现在安装
inline void Click(const xcclic::UpdateStatus &u)
{
	if (u.stage == xcclic::UpdateStage::Available || u.stage == xcclic::UpdateStage::Failed)
		xcclic::DownloadUpdate();
	else if (u.stage == xcclic::UpdateStage::Ready && !u.launched)
		xcclic::InstallUpdateNow();
}

} // namespace slupd
