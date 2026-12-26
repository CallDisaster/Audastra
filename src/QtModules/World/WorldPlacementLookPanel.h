#pragma once

#include "War3MapCore/Services/PlacementCreation.h"

#include <QWidget>

#include <cstdint>
#include <optional>

class QCheckBox;
class QComboBox;

namespace War3Map::Modules {

// 摆放页里决定装饰物和可破坏物放下去是什么样子的几项：第几种变化、朝向、大小。
// 随机的取法见 Services::ChoosePlacementLook。三个随机开关记在设置里，默认和原版编辑器一样全开。
class WorldPlacementLookPanel final : public QWidget {
    Q_OBJECT

public:
    explicit WorldPlacementLookPanel(QWidget* parent = nullptr);

    void Start();                                          // 换了要摆放的类型
    void SetType(const Services::PlacementTypePose& pose); // 这个类型的物编；没变时什么也不做
    void Next();                                           // 放下一个以后换下一个样子
    [[nodiscard]] const Services::PlacementLook& Look() const noexcept { return look_; }

signals:
    void Changed(); // 作者改了开关，或自己挑了一种

private:
    void Choose();
    Services::PlacementTypePose pose_;
    Services::PlacementLook look_;
    std::uint64_t seed_ = 0;
    // 作者挑的那一种。随机变化开着时只管下一个，放下以后又随机。
    std::optional<std::uint32_t> picked_;
    QComboBox* variation_ = nullptr;
    QCheckBox* randomVariation_ = nullptr;
    QCheckBox* randomFacing_ = nullptr;
    QCheckBox* randomScale_ = nullptr;
};

} // namespace War3Map::Modules
