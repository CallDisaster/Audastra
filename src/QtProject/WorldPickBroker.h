#pragma once

#include "War3MapCore/Services/WorldSelection.h"

#include <QObject>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace War3Map::QtProject {

// “在地图中选择”的跨模块会话（原版 WE 参数窗口的选择单位 / 区域 / 镜头）。发起方（触发器参数等）登记一次请求，
// 世界页进入点选模式，把点到的对象身份交回。能否接受、换成什么值由发起方用共用服务判定
// （Services::ResolveMapPick），世界页不认识触发器。同一时间只有一个请求，新请求顶替旧请求。
// 不编辑地图、不建撤销、不依赖界面控件；模块之间不互相 include，只经由这里。
class WorldPickBroker final : public QObject {
    Q_OBJECT
public:
    // 发起方对点到对象的判定：接受并结束；拒绝并继续等待（世界页显示原因）；放弃（来源已变，结束并说明）。
    enum class Verdict { Accept, Reject, Abort };
    struct OfferResult {
        Verdict verdict = Verdict::Reject;
        QString message;
    };
    // Picked 已接受；Cancelled 按 Esc 或发起方取消；Left 离开世界页或换了工具；Superseded 被新请求顶替；Aborted 发起方放弃。
    enum class End { Picked, Cancelled, Left, Superseded, Aborted };
    struct Request {
        QString subject;                                 // 提示里的对象名，如“单位”
        std::vector<Services::WorldCategory> categories;  // 可接受的世界对象类别（世界页据此显示区域 / 镜头）
        // 不改状态的预判（如 Services::MapPickCandidates）：世界页只让这些对象被命中，其余让开。为空时只按类别。
        std::function<bool(const Services::WorldObjectId&)> eligible;
        std::function<OfferResult(const Services::WorldObjectId&)> offer;
        // 给了它就也接受地面上的点（世界坐标；z 是显示地面的高度，点在地形外时没有）。点中可接受的对象时对象优先。
        std::function<OfferResult(double x, double y, std::optional<double> z)> offerPoint;
        std::function<void(End, const QString& message)> finished;
    };

    explicit WorldPickBroker(QObject* parent = nullptr);
    ~WorldPickBroker() override;

    // 能点选的一方（世界页）登记自己；没有登记时发起方不显示入口。
    void SetServer(QObject* server);
    [[nodiscard]] bool HasServer() const noexcept { return !server_.isNull(); }

    // 开始请求；已有请求先以 Superseded 结束。返回本次请求的序号。
    std::uint64_t Begin(Request request);
    // 世界页：点到对象。Accept / Abort 结束会话，Reject 继续等待；没有请求时返回 Reject。
    OfferResult Offer(const Services::WorldObjectId& picked);
    // 世界页：点到地面。请求不接受点时返回 Reject，不改状态。
    OfferResult OfferPoint(double x, double y, std::optional<double> z);
    // 结束当前请求（serial 非 0 时只结束这一次请求，已被顶替则不动）。
    void Cancel(End reason = End::Cancelled, std::uint64_t serial = 0);
    [[nodiscard]] bool Active() const noexcept { return request_.has_value(); }
    [[nodiscard]] std::uint64_t Serial() const noexcept { return request_ ? serial_ : 0; }
    [[nodiscard]] const Request* Current() const noexcept { return request_ ? &*request_ : nullptr; }

signals:
    // 请求开始或结束：世界页据此进入或退出点选模式。
    void Changed();

private:
    void Finish(End end, const QString& message);
    OfferResult Settle(const std::function<OfferResult()>& offer);

    QPointer<QObject> server_;
    std::optional<Request> request_;
    std::uint64_t serial_ = 0;
};

} // namespace War3Map::QtProject
