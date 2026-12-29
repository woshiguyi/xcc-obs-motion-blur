// Modified 2026-12-30 by 相处 (XCC): brand text/colours only; panel logic unchanged.
#include "xcc-ui.h"
#include "xcc-license.h"
#include "xcc-update-card.h"

#include <obs-module.h>

#include <windows.h>

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QRadialGradient>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSet>
#include <QTimerEvent>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iterator>

// Note: no signals, connect(), qobject_cast or Q_OBJECT anywhere in this file.
// The Qt DLLs are delay-loaded, and those would import Qt's staticMetaObject
// data, which a delay-loaded DLL cannot provide. Timers and event overrides
// only.

namespace {

QPointer<QObject> g_scan;
bool g_uiActive = false;
QString g_checkPath; // pink check-box tick (data/ui/check.png)
constexpr double kPi = 3.14159265358979323846;

QString UiFile(const char *name)
{
	char rel[128];
	snprintf(rel, sizeof(rel), "ui/%s", name);
	char *path = obs_module_file(rel);
	if (!path)
		return {};
	const QString relPath = QString::fromUtf8(path);
	bfree(path);
	wchar_t full[MAX_PATH * 2];
	if (!GetFullPathNameW((const wchar_t *)relPath.utf16(), (DWORD)std::size(full), full, nullptr))
		return {};
	return QString::fromWCharArray(full);
}

QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

// A 1x and a 2x bitmap; draws whichever suits the screen.
struct Art {
	QPixmap x1, x2;
	void Load(const char *name1, const char *name2)
	{
		x1.load(UiFile(name1));
		x2.load(UiFile(name2));
		if (!x2.isNull())
			x2.setDevicePixelRatio(2.0);
	}
	const QPixmap &For(qreal dpr) const { return (dpr > 1.25 && !x2.isNull()) || x1.isNull() ? x2 : x1; }
};

Art g_badge, g_girl;
QPixmap g_girlFaded[2]; // girl with the left and bottom edges faded out

const QPixmap &GirlFaded(qreal dpr)
{
	const bool hi = (dpr > 1.25 && !g_girl.x2.isNull()) || g_girl.x1.isNull();
	QPixmap &cached = g_girlFaded[hi ? 1 : 0];
	if (cached.isNull()) {
		const QPixmap &src = g_girl.For(dpr);
		if (src.isNull())
			return cached;
		QImage img = src.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
		QPainter p(&img);
		p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
		QLinearGradient h(0, 0, img.width(), 0);
		h.setColorAt(0.0, QColor(0, 0, 0, 0));
		h.setColorAt(0.34, QColor(0, 0, 0, 255));
		p.fillRect(img.rect(), h);
		QLinearGradient v(0, 0, 0, img.height());
		v.setColorAt(0.52, QColor(0, 0, 0, 255));
		v.setColorAt(0.96, QColor(0, 0, 0, 0));
		p.fillRect(img.rect(), v);
		p.end();
		cached = QPixmap::fromImage(img);
		cached.setDevicePixelRatio(src.devicePixelRatio());
	}
	return cached;
}

QFont UiFont(qreal px, int weight, qreal spacing = 0)
{
	QFont f;
	f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Microsoft YaHei")});
	f.setPixelSize(qRound(px));
	f.setWeight(QFont::Weight(weight));
	if (spacing != 0)
		f.setLetterSpacing(QFont::AbsoluteSpacing, spacing);
	f.setHintingPreference(QFont::PreferNoHinting);
	return f;
}

QColor Rgba(int r, int g, int b, double a)
{
	return QColor(r, g, b, (int)std::lround(std::clamp(a, 0.0, 1.0) * 255));
}

QColor Mix(const QColor &a, const QColor &b, double k)
{
	return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * k, a.greenF() + (b.greenF() - a.greenF()) * k,
				a.blueF() + (b.blueF() - a.blueF()) * k, a.alphaF() + (b.alphaF() - a.alphaF()) * k);
}

/* ------------------------------------------------------------------------ */

class XccHeader;
QSet<XccHeader *> g_headers;

class XccHeader : public QWidget {
public:
	XccHeader(uint64_t id, QWidget *parent) : QWidget(parent), id_(id)
	{
		g_headers.insert(this);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setMinimumWidth(360);
		setMouseTracking(true);
		// 卡密输入框（未授权时显示在激活卡片里）
		keyEdit_ = new QLineEdit(this);
		keyEdit_->setPlaceholderText(T("License.Placeholder"));
		keyEdit_->setMaxLength(40);
		keyEdit_->setStyleSheet(QStringLiteral(
			"QLineEdit{background:#1b171f;border:1px solid #4a3f4c;border-radius:5px;color:#ffffff;"
			"padding:0px 8px;font-size:13px;selection-background-color:#ff5fa2;}"
			"QLineEdit:focus{border:1px solid #ff5fa2;}"));
		keyEdit_->installEventFilter(this);
		keyEdit_->hide();
		clock_.start();
		animTimer_ = startTimer(33);
		pollTimer_ = startTimer(250);
		Poll();
	}
	~XccHeader() override { g_headers.remove(this); }

	QSize sizeHint() const override { return QSize(560, HeightFor(width() > 0 ? width() : 560)); }
	QSize minimumSizeHint() const override { return QSize(360, HeightFor(360)); }

protected:
	void timerEvent(QTimerEvent *e) override
	{
		if (e->timerId() == animTimer_) {
			if (isVisible())
				update();
		} else if (e->timerId() == pollTimer_) {
			Poll();
		}
	}

	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		FitHeight();
		LayoutLicense();
	}

	// 在卡密输入框里按回车 = 点“激活”
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (o == keyEdit_ && e->type() == QEvent::KeyPress) {
			const int k = static_cast<QKeyEvent *>(e)->key();
			if (k == Qt::Key_Return || k == Qt::Key_Enter) {
				SubmitKey();
				return true;
			}
		}
		return QWidget::eventFilter(o, e);
	}

	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
		const double t = clock_.elapsed() / 1000.0;
		const qreal w = width();
		DrawBanner(p, QRectF(0, 0, w, kBannerH), t);
		qreal y = kBannerH + kGap;
		if (slupd::Visible(upd_)) { // 有新版本：横幅下面一张小卡片
			slupd::Draw(p, UpdRect(), upd_, t, hover_ == 3, pressed_ == 3, PLUGIN_VERSION_STRING);
			y += UpdOffset();
		}
		if (!licensed_) { // 未授权：激活卡片代替状态卡片
			DrawLicense(p, QRectF(0, y, w, LicHeight(w)), t);
			DrawButtons(p, 0, t);
			return;
		}
		DrawCard(p, QRectF(0, y, w, kCardH), t);
		y += kCardH;
		if (card_.lagged > 0) {
			y += 6;
			DrawLag(p, QRectF(0, y, w, LagHeight(w)), t);
			y += LagHeight(w);
		}
		if (ShowExpire()) {
			y += 6;
			DrawExpire(p, QRectF(0, y, w, ExpireHeight(w)));
			y += ExpireHeight(w);
		}
		DrawButtons(p, y + kGap, t);
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		const int over = ButtonAt(e->position());
		if (over != hover_) {
			hover_ = over;
			setCursor(over >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
			update();
		}
	}
	void leaveEvent(QEvent *) override
	{
		hover_ = -1;
		pressed_ = -1;
		setCursor(Qt::ArrowCursor);
		update();
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton) {
			pressed_ = ButtonAt(e->position());
			update();
		}
	}
	void mouseReleaseEvent(QMouseEvent *e) override
	{
		const int b = ButtonAt(e->position());
		if (e->button() == Qt::LeftButton && b >= 0 && b == pressed_) {
			clicked_[b] = clock_.elapsed() / 1000.0;
			if (b == 3) {
				slupd::Click(upd_); // 更新 / 重试 / 现在安装
				Poll();
			} else if (b == 0) {
				if (licensed_)
					Poll(); // the card refreshes itself; this just makes it immediate
				else
					xcclic::Recheck(); // 重新验证
			} else if (b == 1) {
				FlowBlurCollectLogs();
				collectingUntil_ = clock_.elapsed() / 1000.0 + 6.0;
			} else {
				SubmitKey(); // 激活
			}
		}
		pressed_ = -1;
		update();
	}

private:
	static constexpr qreal kBannerH = 104, kGap = 10, kCardH = 12 + 20 + 8 + 44 + 10, kButtonH = 28;

	void Poll()
	{
		// 授权状态变了：切换激活卡片 / 状态卡片，重新排版
		const bool lic = xcclic::Licensed();
		const xcclic::Status ls = xcclic::GetStatus();
		if (lic != licensed_ || ls.generation != lic_.generation || ls.state != lic_.state) {
			const bool wasLicensed = licensed_;
			licensed_ = lic;
			lic_ = ls;
			if (licensed_ && !wasLicensed)
				keyEdit_->clear();
			LayoutLicense();
			FitHeight();
			update();
		}
		const xcclic::UpdateStatus u = xcclic::GetUpdate();
		if (u.generation != upd_.generation) {
			const bool relayout = slupd::Visible(u) != slupd::Visible(upd_);
			upd_ = u;
			if (relayout) {
				LayoutLicense();
				FitHeight();
			}
			update();
		}

		XccCard c;
		if (!FlowBlurGetCard(id_, c))
			return;
		const double now = clock_.elapsed() / 1000.0;
		auto changed = [](double a, double b, double eps) { return std::fabs(a - b) >= eps; };
		if (c.kind == 4 && card_.kind == 4) {
			if (changed(c.gpu_ms, card_.gpu_ms, 0.05)) tick_[0] = now;
			if (changed(c.source_fps, card_.source_fps, 0.5)) tick_[1] = now;
			if (changed(c.obs_fps, card_.obs_fps, 0.5) || changed(c.obs_ms, card_.obs_ms, 0.05)) tick_[2] = now;
			if (changed(c.peak_ms, card_.peak_ms, 0.05)) tick_[3] = now;
		}
		if (c.lagged > 0 && card_.lagged == 0)
			lagSince_ = now;
		card_ = c;
		FitHeight();
	}

	void FitHeight()
	{
		const int h = HeightFor(width() > 0 ? width() : 560);
		if (h != height() || minimumHeight() != h) {
			setFixedHeight(h);
			updateGeometry();
		}
	}

	QString LagText() const
	{
		char buf[512];
		snprintf(buf, sizeof(buf), obs_module_text("Card.LagFmt"), card_.lagged);
		return QString::fromUtf8(buf);
	}
	qreal LagHeight(qreal w) const
	{
		const QFontMetricsF fm(UiFont(12, 400));
		return 16 + fm.boundingRect(QRectF(0, 0, std::max<qreal>(120, w - 32), 1000), Qt::TextWordWrap, LagText()).height();
	}
	// 快到期提醒（最后 3 天）：状态卡片下面一张玫红色的提示，写着到期时间和续费的客服微信
	int64_t ExpireLeftSec() const
	{
		if (!licensed_ || lic_.expires <= 0 || lic_.serverTime <= 0)
			return -1;
		return lic_.expires - lic_.serverTime;
	}
	bool ShowExpire() const
	{
		const int64_t left = ExpireLeftSec();
		return left > 0 && left <= 3 * 86400;
	}
	QString ExpireText() const
	{
		const time_t e = (time_t)lic_.expires;
		tm lt = {};
		localtime_s(&lt, &e);
		char when[32];
		strftime(when, sizeof(when), "%m-%d %H:%M", &lt);
		const int64_t left = ExpireLeftSec();
		char buf[512];
		if (left <= 86400)
			snprintf(buf, sizeof(buf), obs_module_text("License.ExpireTodayFmt"), when);
		else
			snprintf(buf, sizeof(buf), obs_module_text("License.ExpireSoonFmt"), (int)std::ceil(left / 86400.0), when);
		return QString::fromUtf8(buf);
	}
	qreal ExpireHeight(qreal w) const
	{
		const QFontMetricsF fm(UiFont(12, 400));
		return 16 + fm.boundingRect(QRectF(0, 0, std::max<qreal>(120, w - 32), 1000), Qt::TextWordWrap, ExpireText()).height();
	}
	// 新版本卡片（横幅下面，有新版本时才有）
	qreal UpdOffset() const { return slupd::Visible(upd_) ? slupd::kHeight + kGap : 0; }
	QRectF UpdRect() const { return QRectF(0, kBannerH + kGap, width(), slupd::kHeight); }

	int HeightFor(int w) const
	{
		qreal h = kBannerH + kGap + UpdOffset();
		if (!licensed_) {
			h += LicHeight(w);
		} else {
			h += kCardH;
			if (card_.lagged > 0)
				h += 6 + LagHeight(w);
			if (ShowExpire())
				h += 6 + ExpireHeight(w);
		}
		h += kGap + kButtonH;
		return (int)std::ceil(h) + 2;
	}

	/* ---- 激活卡片（未授权时） ---------------------------------------- */

	static constexpr qreal kLicPad = 12, kLicTitleH = 20, kLicInputH = 30, kLicFootH = 16;

	QString LicTitle() const
	{
		switch (lic_.state) {
		case xcclic::State::NoKey: return T("License.TitleNoKey");
		case xcclic::State::Offline: return T("License.TitleOffline");
		case xcclic::State::Rejected: {
			// 被拒时标题写明原因（卡密已到期 / 已被停用…），没有对应文字就用通用的
			const std::string key = "License.CardTitle." + lic_.reason;
			const char *title = obs_module_text(key.c_str());
			return key != title ? QString::fromUtf8(title) + T("License.TitlePausedSuffix") : T("License.TitleRejected");
		}
		default: return T("License.TitleChecking");
		}
	}
	QString LicMessage() const
	{
		if (!lic_.submitError.empty())
			return QString::fromUtf8(LicenseCodeText(lic_.submitError).c_str());
		switch (lic_.state) {
		case xcclic::State::NoKey: return T("License.NoKey");
		case xcclic::State::Offline: return T("License.Offline");
		case xcclic::State::Rejected: return QString::fromUtf8(LicenseCodeText(lic_.reason).c_str());
		default: return T("License.CheckingMsg");
		}
	}
	qreal LicMsgHeight(qreal w) const
	{
		const QFontMetricsF fm(UiFont(12, 400));
		return std::max<qreal>(18, fm.boundingRect(QRectF(0, 0, std::max<qreal>(120, w - 32), 1000), Qt::TextWordWrap,
							   LicMessage())
						   .height());
	}
	qreal LicHeight(qreal w) const
	{
		return kLicPad + kLicTitleH + 6 + LicMsgHeight(w) + 10 + kLicInputH + 10 + kLicFootH + kLicPad;
	}
	qreal LicInputTop() const { return kBannerH + kGap + UpdOffset() + kLicPad + kLicTitleH + 6 + LicMsgHeight(width()) + 10; }
	QRectF ActivateRect() const
	{
		const QFontMetricsF fm(UiFont(13, 700));
		const qreal bw = std::max(fm.horizontalAdvance(T("License.Activate")), fm.horizontalAdvance(T("License.Checking"))) + 36;
		return QRectF(width() - 14 - bw, LicInputTop(), bw, kLicInputH);
	}	// 输入框跟着卡片走；授权后藏起来
	void LayoutLicense()
	{
		if (!keyEdit_)
			return;
		if (licensed_) {
			keyEdit_->hide();
			return;
		}
		const QRectF a = ActivateRect();
		keyEdit_->setGeometry(QRect(18, (int)LicInputTop(), std::max(80, (int)(a.left() - 8 - 18)), (int)kLicInputH));
		keyEdit_->show();
	}
	void SubmitKey()
	{
		const QString text = keyEdit_ ? keyEdit_->text().trimmed() : QString();
		xcclic::SubmitKey(text.toUtf8().toStdString());
		Poll();
	}

	void DrawLicense(QPainter &p, const QRectF &r, double t)
	{
		QPainterPath shape;
		shape.addRoundedRect(r, 10, 10);
		p.fillPath(shape, QColor("#26202a"));
		p.save();
		p.setClipPath(shape);
		QLinearGradient top(0, r.top(), 0, r.top() + 24);
		top.setColorAt(0, Rgba(255, 255, 255, 0.05));
		top.setColorAt(1, Rgba(255, 255, 255, 0));
		p.fillRect(r, top);
		// 左边的竖条：粉 → 冰蓝缓慢流动（和运行中的状态卡片一样的配色）
		const qreal flow = std::fmod(t / 3.0, 1.0) * r.height() * 2;
		QLinearGradient bar(0, r.top() - flow, 0, r.top() - flow + r.height() * 2);
		bar.setSpread(QGradient::RepeatSpread);
		bar.setColorAt(0, QColor("#ff5fa2"));
		bar.setColorAt(0.5, lic_.state == xcclic::State::Offline ? QColor("#f5a524") : QColor("#7fd8ff"));
		bar.setColorAt(1, QColor("#ff5fa2"));
		p.fillRect(QRectF(r.left(), r.top(), 4, r.height()), bar);
		// 右上角淡淡的粉色光
		QRadialGradient glow(QPointF(r.right(), r.top()), r.width() * 0.5);
		glow.setColorAt(0, Rgba(255, 95, 162, 0.10));
		glow.setColorAt(1, Rgba(255, 95, 162, 0));
		p.fillRect(r, glow);
		p.restore();

		const qreal rowY = r.top() + kLicPad;
		// 呼吸的圆点：粉 = 需要激活 / 被拒，橙 = 连不上，冰蓝 = 验证中
		const QColor dot = lic_.state == xcclic::State::Offline     ? QColor("#f5a524")
				   : (lic_.busy || lic_.state == xcclic::State::Checking) ? QColor("#7fd8ff")
										       : QColor("#ff5fa2");
		const double breathe = 0.5 + 0.5 * std::sin(t * 2 * kPi / 2.0);
		const QPointF dc(r.left() + 20, rowY + 10);
		QColor halo = dot;
		halo.setAlphaF(0.35 * (1 - breathe));
		p.setPen(Qt::NoPen);
		p.setBrush(halo);
		p.drawEllipse(dc, 4 + 5 * breathe, 4 + 5 * breathe);
		p.setBrush(dot);
		p.drawEllipse(dc, 4, 4);

		// 标题 + 右边的机器码
		char machine[96];
		snprintf(machine, sizeof(machine), obs_module_text("License.MachineFmt"), xcclic::MachineShort().c_str());
		const QString meta = QString::fromUtf8(machine);
		const qreal metaW = QFontMetricsF(UiFont(11, 400)).horizontalAdvance(meta);
		p.setFont(UiFont(11, 400));
		p.setPen(QColor("#a996a5"));
		p.drawText(QRectF(r.right() - 14 - metaW - 2, rowY, metaW + 2, kLicTitleH), Qt::AlignRight | Qt::AlignVCenter,
			   meta);
		p.setFont(UiFont(14, 700));
		p.setPen(Qt::white);
		p.drawText(QRectF(r.left() + 32, rowY, std::max<qreal>(80, r.width() - 46 - metaW - 16), kLicTitleH),
			   Qt::AlignLeft | Qt::AlignVCenter, LicTitle());

		// 说明文字（输错卡密时是粉色）
		const qreal msgY = rowY + kLicTitleH + 6;
		p.setFont(UiFont(12, 400));
		p.setPen(lic_.submitError.empty() ? QColor("#c9bfd0") : QColor("#ffb3d4"));
		p.drawText(QRectF(r.left() + 18, msgY, r.width() - 32, LicMsgHeight(r.width())),
			   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, LicMessage());

		// 最下面：已保存卡密的缩写 + 售后
		QString foot;
		if (!lic_.keyHint.empty())
			foot = T("License.KeyLabel") + QStringLiteral(" ") + QString::fromUtf8(lic_.keyHint.c_str()) +
			       QStringLiteral(" · ");
		foot += T("Foot.Support") + QStringLiteral("  / ");
		p.setFont(UiFont(11, 400));
		p.setPen(QColor("#8f8495"));
		p.drawText(QRectF(r.left() + 18, r.bottom() - kLicPad - kLicFootH, r.width() - 32, kLicFootH),
			   Qt::AlignLeft | Qt::AlignVCenter, foot);
	}
	// 授权有效时显示在按钮右边：授权有效 · 剩 N 天（YYYY-MM-DD 到期）
	QString LicenseLine() const
	{
		if (lic_.expires <= 0)
			return T("License.Permanent");
		const time_t e = (time_t)lic_.expires;
		tm lt = {};
		localtime_s(&lt, &e);
		char date[32];
		strftime(date, sizeof(date), "%Y-%m-%d", &lt);
		const int left = (int)std::ceil((double)(lic_.expires - lic_.serverTime) / 86400.0);
		char buf[256];
		snprintf(buf, sizeof(buf), obs_module_text("License.ValidFmt"), std::max(0, left), date);
		return QString::fromUtf8(buf);
	}

	/* buttons: drawn here so they sit flush with the card's left edge.
	   0 = 刷新状态（未授权时是“重新验证”），1 = 收集日志，2 = 激活（只在激活卡片里） */
	QString ButtonLabel(int i) const
	{
		if (i == 1)
			return T("CollectLogs");
		if (i == 2)
			return lic_.busy ? T("License.Checking") : T("License.Activate");
		if (licensed_)
			return T("Status.Refresh");
		return lic_.busy ? T("License.Checking") : T("License.Recheck");
	}
	qreal ButtonsTop() const
	{
		qreal y = kBannerH + kGap + UpdOffset();
		if (!licensed_)
			return y + LicHeight(width()) + kGap;
		y += kCardH + kGap;
		if (card_.lagged > 0)
			y += 6 + LagHeight(width());
		if (ShowExpire())
			y += 6 + ExpireHeight(width());
		return y;
	}
	QRectF ButtonRect(int i) const
	{
		if (i == 2)
			return ActivateRect();
		const qreal y = ButtonsTop();
		const QFontMetricsF fm(UiFont(12.5, 400));
		qreal w0 = fm.horizontalAdvance(ButtonLabel(0));
		if (!licensed_) // 文字在“重新验证 / 验证中…”之间切换时按钮不跳
			w0 = std::max(fm.horizontalAdvance(T("License.Recheck")), fm.horizontalAdvance(T("License.Checking")));
		w0 += 28;
		const qreal w1 = fm.horizontalAdvance(ButtonLabel(1)) + 28;
		return i == 0 ? QRectF(0, y, w0, kButtonH) : QRectF(w0 + 8, y, w1, kButtonH);
	}
	int ButtonAt(const QPointF &pt) const
	{
		if (slupd::Visible(upd_) && slupd::ButtonRect(UpdRect(), upd_).contains(pt))
			return 3; // 新版本卡片上的按钮
		for (int i = 0; i < 3; ++i) {
			if (i == 2 && licensed_)
				continue;
			if (ButtonRect(i).contains(pt))
				return i;
		}
		return -1;
	}
	void DrawButtons(QPainter &p, qreal, double t)
	{
		for (int i = 0; i < 3; ++i) {
			if (i == 2 && licensed_)
				continue;
			const QRectF r = ButtonRect(i);
			const bool hot = hover_ == i, down = pressed_ == i;
			const double since = t - clicked_[i];
			const double flash = since >= 0 && since < 0.6 ? 1 - since / 0.6 : 0;
			if (i == 2) { // 激活：粉色主按钮
				QLinearGradient g(r.topLeft(), r.topRight());
				g.setColorAt(0, down ? QColor("#e04a8c") : hot ? QColor("#ff77b2") : QColor("#ff5fa2"));
				g.setColorAt(1, down ? QColor("#b8387a") : hot ? QColor("#e0559a") : QColor("#d9468c"));
				p.setPen(Qt::NoPen);
				p.setBrush(g);
				p.drawRoundedRect(r, 5, 5);
				if (flash > 0) {
					p.setBrush(Rgba(255, 255, 255, 0.25 * flash));
					p.drawRoundedRect(r, 5, 5);
				}
				p.setFont(UiFont(13, 700));
				p.setPen(Qt::white);
				p.drawText(r, Qt::AlignCenter, ButtonLabel(i));
				continue;
			}
			QColor bg = down ? QColor("#3a2c37") : hot ? QColor("#363140") : QColor("#30333f");
			bg = Mix(bg, QColor("#5a2a48"), flash * 0.7);
			QColor border = hot || down ? QColor("#ff5fa2") : QColor("#3e4250");
			p.setPen(QPen(border, 1));
			p.setBrush(bg);
			p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
			p.setFont(UiFont(12.5, 400));
			p.setPen(QColor("#dfe0e8"));
			p.drawText(r, Qt::AlignCenter, ButtonLabel(i));
		}
		// 按钮右边：打包日志时显示进度提示，平时显示授权有效期
		const QRectF r1 = ButtonRect(1);
		const QRectF side(r1.right() + 12, r1.top(), std::max<qreal>(0, width() - r1.right() - 12), r1.height());
		if (t < collectingUntil_) {
			const double a = std::min(1.0, (collectingUntil_ - t) / 0.8);
			p.setFont(UiFont(11.5, 400));
			p.setPen(Rgba(159, 220, 255, 0.9 * a));
			p.drawText(side, Qt::AlignLeft | Qt::AlignVCenter, T("Card.Collecting"));
		} else if (licensed_) {
			p.setFont(UiFont(11.5, 400));
			p.setPen(QColor("#8f8495"));
			p.drawText(side, Qt::AlignRight | Qt::AlignVCenter, LicenseLine());
		}
	}

	/* banner: night blue-plum into pink, an ice-blue glow bottom left, speed
	   lines streaking right to left, the badge dashing with two afterimages
	   every 5 s, italic word mark with a light sweep, the girl peeking in */
	void DrawBanner(QPainter &p, const QRectF &r, double t)
	{
		const qreal dpr = devicePixelRatioF();
		QPainterPath shape;
		shape.addRoundedRect(r, 14, 14);
		p.save();
		p.setClipPath(shape);

		const qreal drift = std::sin(t * 0.35) * 40.0;
		QLinearGradient base(r.left() - 60 + drift, r.top() - 40, r.right() + 60 + drift, r.bottom() + 120);
		base.setColorAt(0.00, QColor("#1d1440"));
		base.setColorAt(0.42, QColor("#4b2a8f"));
		base.setColorAt(0.80, QColor("#7c4dd6"));
		base.setColorAt(1.00, QColor("#b06ee8"));
		p.fillRect(r, base);
		QRadialGradient pinkTop(QPointF(r.right(), r.top()), r.width() * 0.55);
		pinkTop.setColorAt(0, Rgba(255, 156, 203, 0.85));
		pinkTop.setColorAt(1, Rgba(255, 156, 203, 0));
		p.fillRect(r, pinkTop);
		QRadialGradient ice(QPointF(r.left(), r.bottom()), r.width() * 0.42);
		ice.setColorAt(0, Rgba(44, 127, 196, 0.9));
		ice.setColorAt(1, Rgba(44, 127, 196, 0));
		p.fillRect(r, ice);
		QRadialGradient glow(QPointF(r.left() + 62, r.top() + 52), 96);
		glow.setColorAt(0, Rgba(120, 210, 255, 0.35));
		glow.setColorAt(1, Rgba(120, 210, 255, 0));
		p.fillRect(r, glow);
		QLinearGradient gloss(0, r.top(), 0, r.top() + r.height() * 0.46);
		gloss.setColorAt(0, Rgba(255, 255, 255, 0.13));
		gloss.setColorAt(1, Rgba(255, 255, 255, 0));
		p.fillRect(QRectF(r.left(), r.top(), r.width(), r.height() * 0.46), gloss);

		// speed lines: bright head on the left, tail fading to the right. They
		// run in the bands above and below the text, so none crosses a letter.
		struct Line { qreal y, len, dur, phase, h; bool iceBlue; };
		static const Line lines[] = {{0.06, 140, 1.9, 0.0, 2, false}, {0.11, 220, 2.6, 0.3, 2, true},
					     {0.155, 100, 1.6, 0.75, 2, false}, {0.88, 180, 2.2, 0.14, 2, true},
					     {0.93, 120, 2.9, 0.65, 3, false}, {0.97, 90, 1.4, 0.43, 2, true}};
		for (const Line &l : lines) {
			const double k = std::fmod(t / l.dur + l.phase, 1.0);
			const qreal x = r.right() + 40 - k * (r.width() + 80 + l.len);
			const double a = k < 0.12 ? k / 0.12 : k > 0.88 ? (1 - k) / 0.12 : 1;
			QLinearGradient g(x, 0, x + l.len, 0);
			g.setColorAt(0, Rgba(255, 255, 255, 0.95 * a * 0.75));
			g.setColorAt(0.3, l.iceBlue ? Rgba(120, 210, 255, 0.6 * a * 0.75) : Rgba(255, 150, 200, 0.6 * a * 0.75));
			g.setColorAt(1, Rgba(255, 255, 255, 0));
			p.setPen(Qt::NoPen);
			p.setBrush(g);
			p.drawRoundedRect(QRectF(x, r.top() + r.height() * l.y, l.len, l.h), 1, 1);
		}

		// girl peeking in from the right edge
		const QPixmap &girl = GirlFaded(dpr);
		if (!girl.isNull() && r.width() >= 420) {
			const QSizeF gs = girl.deviceIndependentSize();
			const qreal bob = std::sin(t * 2 * kPi / 6.0 + 0.8) * 2.0;
			p.drawPixmap(QPointF(r.right() - gs.width() + 30, r.top() - 2 + bob), girl);
		}

		// badge, dashing: two fading afterimages slide off to the left
		const QPixmap &badge = g_badge.For(dpr);
		const qreal bx = r.left() + 8;
		if (!badge.isNull()) {
			const QSizeF bs = badge.deviceIndependentSize();
			const qreal bob = std::sin(t * 2 * kPi / 5.0) * 2.5;
			const qreal by = r.top() + (r.height() - bs.height()) / 2 + bob;
			const double d = std::fmod(t, 5.0) / 5.0;
			if (d > 0.58) {
				const double k = (d - 0.58) / 0.42;
				const double in = k < 0.15 ? k / 0.15 : 1.0;
				const double fade = in * (1 - k);
				p.save();
				p.setOpacity(0.22 * fade);
				p.drawPixmap(QPointF(bx - 38 * k, by), badge);
				p.setOpacity(0.4 * fade);
				p.drawPixmap(QPointF(bx - 18 * k, by), badge);
				p.restore();
			}
			p.drawPixmap(QPointF(bx, by), badge);
		}

		// word mark (italic), subtitle, chips
		const qreal x = r.left() + 8 + 104 + 14;
		QPainterPath name;
		name.addText(QPointF(0, 0), UiFont(26, 800, 2.0), QStringLiteral("相处 光流动态模糊"));
		QTransform slant;
		slant.translate(x, r.top() + 37);
		slant.shear(-0.2, 0);
		name = slant.map(name);
		QLinearGradient chrome(0, r.top() + 18, 0, r.top() + 38);
		chrome.setColorAt(0.00, QColor("#ffffff"));
		chrome.setColorAt(0.45, QColor("#fbeef5"));
		chrome.setColorAt(0.56, QColor("#e6cdda"));
		chrome.setColorAt(1.00, QColor("#ffffff"));
		p.fillPath(name, chrome);
		const double ws = std::fmod(t + 2.2, 7.0) / 7.0;
		if (ws > 0.72) {
			const qreal k = (ws - 0.72) / 0.28;
			const QRectF nb = name.boundingRect();
			const qreal cx = nb.left() - 40 + k * (nb.width() + 80);
			QLinearGradient sweep(cx - 30, 0, cx + 30, 0);
			sweep.setColorAt(0, Rgba(255, 255, 255, 0));
			sweep.setColorAt(0.5, Rgba(255, 255, 255, 0.9));
			sweep.setColorAt(1, Rgba(255, 255, 255, 0));
			p.fillPath(name, sweep);
		}
		p.setFont(UiFont(11.5, 400, 3.2));
		p.setPen(Rgba(235, 245, 255, 0.88));
		p.drawText(QPointF(x + 1, r.top() + 58), T("Card.Subtitle"));
		const QFont chipFont = UiFont(10.5, 500);
		qreal cx = x;
		for (const QString &chip : {QStringLiteral("v" PLUGIN_VERSION_STRING), T("Card.Maker")}) {
			const qreal cw = QFontMetricsF(chipFont).horizontalAdvance(chip) + 18;
			const QRectF chipRect(cx, r.top() + 68, cw, 18);
			p.setPen(QPen(Rgba(255, 255, 255, 0.3), 1));
			p.setBrush(Rgba(255, 255, 255, 0.18));
			p.drawRoundedRect(chipRect.adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
			p.setFont(chipFont);
			p.setPen(Qt::white);
			p.drawText(chipRect, Qt::AlignCenter, chip);
			cx += cw + 6;
		}

		// soft light sweep over the whole banner
		const double ph = std::fmod(t + 6.0, 7.0) / 7.0;
		if (ph < 0.32) {
			const qreal k = ph / 0.32;
			const qreal c = r.left() - r.width() * 0.3 + k * r.width() * 1.6;
			QLinearGradient band(c - r.width() * 0.12, r.top(), c + r.width() * 0.12, r.bottom());
			band.setColorAt(0, Rgba(255, 255, 255, 0));
			band.setColorAt(0.5, Rgba(255, 255, 255, 0.18));
			band.setColorAt(1, Rgba(255, 255, 255, 0));
			p.fillRect(r, band);
		}
		p.restore();
		p.setPen(QPen(Rgba(255, 255, 255, 0.14), 1));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), 14, 14);
	}

	/* status card: dot breathes, the pink / ice-blue bar flows while running,
	   numbers flash softly when they change */
	void DrawCard(QPainter &p, const QRectF &r, double t)
	{
		QPainterPath shape;
		shape.addRoundedRect(r, 10, 10);
		p.fillPath(shape, QColor("#26202a"));
		p.save();
		p.setClipPath(shape);
		QLinearGradient top(0, r.top(), 0, r.top() + 24);
		top.setColorAt(0, Rgba(255, 255, 255, 0.05));
		top.setColorAt(1, Rgba(255, 255, 255, 0));
		p.fillRect(r, top);
		const bool running = card_.kind == 4;
		const qreal flow = running ? std::fmod(t / 3.0, 1.0) * r.height() * 2 : 0;
		QLinearGradient bar(0, r.top() - flow, 0, r.top() - flow + r.height() * 2);
		bar.setSpread(QGradient::RepeatSpread);
		bar.setColorAt(0, QColor("#ff5fa2"));
		bar.setColorAt(0.5, running ? QColor("#7fd8ff") : QColor("#8f8495"));
		bar.setColorAt(1, QColor("#ff5fa2"));
		p.fillRect(QRectF(r.left(), r.top(), 4, r.height()), bar);
		p.restore();

		const qreal rowY = r.top() + 12;
		const QColor dot = running ? QColor("#3fcf9b") : QColor("#8f8495");
		const double breathe = 0.5 + 0.5 * std::sin(t * 2 * kPi / 2.0);
		const QPointF dc(r.left() + 20, rowY + 10);
		if (running) {
			QColor halo = dot;
			halo.setAlphaF(0.35 * (1 - breathe));
			p.setPen(Qt::NoPen);
			p.setBrush(halo);
			p.drawEllipse(dc, 4 + 5 * breathe, 4 + 5 * breathe);
		}
		p.setPen(Qt::NoPen);
		p.setBrush(dot);
		p.drawEllipse(dc, 4, 4);

		const QString meta = QString::fromStdString(card_.meta);
		const qreal metaW = QFontMetricsF(UiFont(11, 400)).horizontalAdvance(meta);
		p.setFont(UiFont(11, 400));
		p.setPen(QColor("#a996a5"));
		p.drawText(QRectF(r.right() - 14 - metaW - 2, rowY, metaW + 2, 20), Qt::AlignRight | Qt::AlignVCenter, meta);
		p.setFont(UiFont(14, 700));
		p.setPen(Qt::white);
		p.drawText(QRectF(r.left() + 32, rowY, std::max<qreal>(80, r.width() - 46 - metaW - 16), 20),
			   Qt::AlignLeft | Qt::AlignVCenter,
			   T(card_.kind == 4 ? "Card.Running" : card_.kind == 0 ? "Card.Waiting" : "Card.Idle"));

		// four numbers (dimmed while not running)
		char v[4][32], extra[32] = "";
		snprintf(v[0], sizeof(v[0]), "%.1f", card_.gpu_ms);
		snprintf(v[1], sizeof(v[1]), "%d", (int)std::lround(card_.source_fps));
		snprintf(v[2], sizeof(v[2]), "%d", (int)std::lround(card_.obs_fps));
		snprintf(v[3], sizeof(v[3]), "%.1f", card_.peak_ms);
		snprintf(extra, sizeof(extra), " %.1f ms", card_.obs_ms);
		const char *units[4] = {" ms", " fps", " fps", " ms"};
		char srcLabel[96];
		snprintf(srcLabel, sizeof(srcLabel), obs_module_text("Card.SourceFmt"), (int)std::lround(card_.repeats));
		const QString labels[4] = {T("Card.Gpu"), QString::fromUtf8(srcLabel), T("Card.Obs"), T("Card.Peak")};
		const qreal colW = (r.width() - 32) / 4;
		const QFont valueFont = UiFont(20, 700), unitFont = UiFont(11, 600), labelFont = UiFont(11, 400),
			    extraFont = UiFont(12, 600);
		const qreal vy = rowY + 20 + 8;
		p.save();
		p.setOpacity(running ? 1.0 : 0.35);
		for (int i = 0; i < 4; ++i) {
			const qreal cx = r.left() + 18 + colW * i;
			const double since = t - tick_[i];
			const double flash = since >= 0 && since < 0.45 ? 1 - since / 0.45 : 0;
			const QColor vc = Mix(QColor("#ffb3d4"), Qt::white, flash);
			const QString value = QString::fromUtf8(v[i]);
			const qreal lift = flash * 2;
			p.setFont(valueFont);
			p.setPen(vc);
			p.drawText(QPointF(cx, vy + 20 - lift), value);
			qreal ux = cx + QFontMetricsF(valueFont).horizontalAdvance(value) + 1;
			p.setFont(unitFont);
			p.setPen(QColor("#c7a9bb"));
			p.drawText(QPointF(ux, vy + 20 - lift), QString::fromUtf8(units[i]));
			if (i == 2) { // OBS: fps plus the average render time
				ux += QFontMetricsF(unitFont).horizontalAdvance(QString::fromUtf8(units[i]));
				p.setFont(extraFont);
				p.drawText(QPointF(ux, vy + 20 - lift), QString::fromUtf8(extra));
			}
			p.setFont(labelFont);
			p.setPen(QColor("#8f8495"));
			p.drawText(QPointF(cx, vy + 38), labels[i]);
		}
		p.restore();
	}

	void DrawLag(QPainter &p, const QRectF &r, double t)
	{
		const double in = std::min(1.0, (t - lagSince_) / 0.45);
		const double ease = 1 - std::pow(1 - std::max(0.0, in), 3);
		p.save();
		p.setOpacity(ease);
		p.translate(0, (1 - ease) * -6);
		QPainterPath shape;
		shape.addRoundedRect(r, 10, 10);
		p.fillPath(shape, QColor("#3a2c18"));
		p.setClipPath(shape);
		p.fillRect(QRectF(r.left(), r.top(), 4, r.height()), QColor("#f5a524"));
		p.setClipping(false);
		p.setFont(UiFont(12, 400));
		p.setPen(QColor("#ffcf7a"));
		p.drawText(r.adjusted(18, 8, -14, -8), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignVCenter, LagText());
		p.restore();
	}

	void DrawExpire(QPainter &p, const QRectF &r)
	{
		p.save();
		QPainterPath shape;
		shape.addRoundedRect(r, 10, 10);
		p.fillPath(shape, QColor("#3a1c2c"));
		p.setClipPath(shape);
		p.fillRect(QRectF(r.left(), r.top(), 4, r.height()), QColor("#ff5fa2"));
		p.setClipping(false);
		p.setFont(UiFont(12, 400));
		p.setPen(QColor("#ffc2dc"));
		p.drawText(r.adjusted(18, 8, -14, -8), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignVCenter, ExpireText());
		p.restore();
	}

	uint64_t id_;
	int animTimer_ = 0, pollTimer_ = 0;
	XccCard card_;
	QElapsedTimer clock_;
	double tick_[4] = {-9, -9, -9, -9};
	double lagSince_ = -9;
	double clicked_[4] = {-9, -9, -9, -9};
	xcclic::UpdateStatus upd_; // 新版本（xcclic::GetUpdate）
	double collectingUntil_ = -9;
	int hover_ = -1, pressed_ = -1;
	QLineEdit *keyEdit_ = nullptr;
	bool licensed_ = true; // 第一次 Poll() 时更新
	xcclic::Status lic_;
};

/* ------------------------------------------------------------------------ */

// Pink to ice-blue sliders and pink check boxes, for this panel only (the
// scroll area holding the filter's properties).
void StylePanel(QWidget *from)
{
	for (QWidget *w = from; w; w = w->parentWidget()) {
		if (!w->inherits("QScrollArea"))
			continue;
		auto *area = static_cast<QScrollArea *>(w);
		if (!area->widget())
			continue;
		QWidget *content = area->widget();
		if (content->property("slStyled").toBool())
			return;
		content->setProperty("slStyled", true);
		QString css = QStringLiteral(
			"QSlider::groove:horizontal{height:4px;background:#3a3e4b;border-radius:2px;}"
			"QSlider::sub-page:horizontal{background:qlineargradient(x1:0,y1:0,x2:1,y2:0,stop:0 #7fd8ff,stop:1 #ff5fa2);border-radius:2px;}"
			"QSlider::add-page:horizontal{background:#3a3e4b;border-radius:2px;}"
			"QSlider::handle:horizontal{background:#ffffff;width:12px;height:12px;margin:-6px 0;border-radius:8px;border:2px solid #ff8cc0;}"
			"QSlider::handle:horizontal:hover{border:2px solid #ff5fa2;}"
			"QCheckBox::indicator{width:14px;height:14px;border-radius:3px;border:1px solid #4a4f60;background:#2c303b;}"
			"QCheckBox::indicator:hover{border:1px solid #ff8cc0;}");
		if (!g_checkPath.isEmpty()) {
			QString path = g_checkPath;
			path.replace('\\', '/');
			css += QStringLiteral("QCheckBox::indicator:checked{border:1px solid #ff5fa2;background:#ff5fa2;image:url(\"%1\");}")
				       .arg(path);
		}
		content->setStyleSheet(css);
		return;
	}
}

// OBS's own "refresh status" / "collect logs" buttons of this panel: the header
// draws its own, so these are hidden.
void HideNativeButtons(QWidget *from)
{
	QWidget *panel = from;
	for (QWidget *w = from; w; w = w->parentWidget())
		if (w->inherits("QScrollArea")) {
			panel = static_cast<QScrollArea *>(w)->widget();
			break;
		}
	if (!panel)
		return;
	const QString names[2] = {T("Status.Refresh"), T("CollectLogs")};
	QList<QObject *> stack{panel};
	while (!stack.isEmpty()) {
		QObject *o = stack.takeLast();
		for (QObject *c : o->children())
			stack.append(c);
		if (!o->isWidgetType() || !o->inherits("QAbstractButton"))
			continue;
		auto *b = static_cast<QAbstractButton *>(o);
		if (b->text() == names[0] || b->text() == names[1])
			b->hide();
	}
}

bool ParseMarker(const QString &text, uint64_t &id)
{
	static const QString tag = QStringLiteral("<!--flow-blur:status:");
	const int at = text.indexOf(tag);
	if (at < 0)
		return false;
	const int start = at + tag.size();
	const int end = text.indexOf(QStringLiteral("-->"), start);
	if (end < 0)
		return false;
	bool ok = false;
	id = text.mid(start, end - start).toULongLong(&ok);
	return ok;
}

void CollectLabels(QObject *parent, QList<QLabel *> &out)
{
	for (QObject *child : parent->children()) {
		if (child->inherits("QLabel"))
			out.append(static_cast<QLabel *>(child));
		CollectLabels(child, out);
	}
}

// Every 0.3 s: new panels of this filter get the header (panels are rebuilt
// by OBS on every settings change); labels where that failed keep the text
// status, refreshed here.
void Scan(bool refreshText)
{
	const auto tops = QApplication::topLevelWidgets();
	for (QWidget *top : tops) {
		if (!top->isVisible())
			continue;
		QList<QLabel *> labels;
		CollectLabels(top, labels);
		for (QLabel *label : labels) {
			const QString text = label->text();
			// footer: open the guide link with the system's default app
			if (!label->property("slFoot").toBool() && text.contains(QStringLiteral("<!--flow-blur:foot-->"))) {
				label->setProperty("slFoot", true);
				label->setTextInteractionFlags(Qt::TextBrowserInteraction);
				label->setOpenExternalLinks(true);
				continue;
			}
			uint64_t id = 0;
			if (!ParseMarker(text, id))
				continue;
			if (!label->property("slSeen").toBool()) {
				label->setProperty("slSeen", true);
				QWidget *parent = label->parentWidget();
				QLayout *layout = parent ? parent->layout() : nullptr;
				if (layout) {
					auto *header = new XccHeader(id, parent);
					if (QLayoutItem *old = layout->replaceWidget(label, header)) {
						delete old;
						label->hide();
						label->setProperty("slHeader", true);
						StylePanel(header);
						HideNativeButtons(header);
						continue;
					}
					delete header;
				}
				blog(LOG_INFO, "[xcc-motion-blur] header could not be placed; the panel keeps the text status");
			}
			if (refreshText && !label->property("slHeader").toBool() && label->isVisible()) {
				std::string html;
				if (FlowBlurStatusHtml(id, html)) {
					const QString next = QString::fromUtf8(html.c_str());
					if (next != text)
						label->setText(next);
				}
			}
		}
	}
}

class Scanner : public QObject {
public:
	explicit Scanner(QObject *parent) : QObject(parent) { startTimer(300); }

protected:
	void timerEvent(QTimerEvent *) override { Scan(++n_ % 2 == 0); } // text refresh every 0.6 s

private:
	unsigned n_ = 0;
};

} // namespace

std::string StatusUiMarker(uint64_t id)
{
	return "<!--flow-blur:status:" + std::to_string(id) + "-->";
}

std::string StatusUiFootMarker()
{
	return "<!--flow-blur:foot-->";
}

void XccUiStart()
{
	// Nothing below may run unless OBS's Qt 6 is already in the process: the Qt
	// DLLs are delay-loaded, and this check comes before the first Qt call.
	HMODULE core = GetModuleHandleW(L"Qt6Core.dll");
	if (!core || !GetModuleHandleW(L"Qt6Widgets.dll")) {
		blog(LOG_INFO, "[xcc-motion-blur] Qt 6 not loaded in this OBS; status stays text, refreshed with the panel");
		return;
	}
	using VersionFn = const char *(*)();
	auto version = (VersionFn)GetProcAddress(core, "qVersion");
	int major = 0, minor = 0;
	if (!version || sscanf(version(), "%d.%d", &major, &minor) != 2 || major != 6 || minor < 3) {
		blog(LOG_INFO, "[xcc-motion-blur] Qt %s is not 6.3 or newer; status stays text", version ? version() : "?");
		return;
	}
	if (!QCoreApplication::instance() || !QCoreApplication::instance()->inherits("QApplication")) {
		blog(LOG_INFO, "[xcc-motion-blur] no QApplication; status stays text");
		return;
	}
	g_badge.Load("badge.png", "badge@2x.png");
	// g_girl intentionally not loaded: original character art removed in rebrand.
	g_checkPath = UiFile("check.png");
	g_scan = new Scanner(QCoreApplication::instance());
	g_uiActive = true;
	blog(LOG_INFO, "[xcc-motion-blur] 相处 panel enabled (Qt %s)", version());
}

bool XccUiActive()
{
	return g_uiActive;
}

void XccUiStop()
{
	g_uiActive = false;
	if (!g_scan)
		return; // never started (no Qt): touch nothing
	delete g_scan.data();
	// Widgets whose code lives in this DLL must not outlive it.
	const auto headers = g_headers;
	for (XccHeader *h : headers)
		delete h;
	g_badge = Art();
	g_girl = Art();
	g_girlFaded[0] = g_girlFaded[1] = QPixmap();
}
