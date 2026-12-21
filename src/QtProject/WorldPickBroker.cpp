#include "WorldPickBroker.h"

#include <utility>

namespace War3Map::QtProject {

WorldPickBroker::WorldPickBroker(QObject* parent) : QObject(parent) {}

// 析构时双方模块可能已先释放：只丢弃请求，不再回调。
WorldPickBroker::~WorldPickBroker() { request_.reset(); }

void WorldPickBroker::SetServer(QObject* server) { server_ = server; }

std::uint64_t WorldPickBroker::Begin(Request request) {
    while (request_) Finish(End::Superseded, {});
    request_ = std::move(request);
    const auto serial = ++serial_;
    emit Changed();
    return serial;
}

WorldPickBroker::OfferResult WorldPickBroker::Offer(const Services::WorldObjectId& picked) {
    if (!request_ || !request_->offer) return {Verdict::Reject, {}};
    // 判定回调里可能顶替或取消本次请求，先复制再调用
    return Settle([offer = request_->offer, picked] { return offer(picked); });
}

WorldPickBroker::OfferResult WorldPickBroker::OfferPoint(double x, double y, std::optional<double> z) {
    if (!request_ || !request_->offerPoint) return {Verdict::Reject, {}};
    return Settle([offer = request_->offerPoint, x, y, z] { return offer(x, y, z); });
}

WorldPickBroker::OfferResult WorldPickBroker::Settle(const std::function<OfferResult()>& offer) {
    const auto serial = serial_;
    auto result = offer();
    if (!request_ || serial_ != serial) return result;
    if (result.verdict == Verdict::Accept) Finish(End::Picked, result.message);
    else if (result.verdict == Verdict::Abort) Finish(End::Aborted, result.message);
    return result;
}

void WorldPickBroker::Cancel(End reason, std::uint64_t serial) {
    if (!request_ || (serial != 0 && serial != serial_)) return;
    Finish(reason, {});
}

// 先退出点选模式（Changed），再通知发起方：发起方可能立刻切回自己的页面。
void WorldPickBroker::Finish(End end, const QString& message) {
    if (!request_) return;
    auto finished = std::move(request_->finished);
    request_.reset();
    emit Changed();
    if (finished) finished(end, message);
}

} // namespace War3Map::QtProject
