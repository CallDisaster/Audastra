#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class QTableWidget;
namespace War3Map { class MapDocument; }
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {

// 地图实例页四张表的内容：0 单位与物品，1 装饰物，2 区域，3 镜头。
// 大图有几万个装饰物，所以只重填变了的行；多出来或少掉的行在原位插入、删除，选中和滚动位置都不动。
class MapEntityRows {
public:
    explicit MapEntityRows(const QtProject::EditorProject& project) : project_(project) {}
    void Show(QTableWidget& table, int kind, const std::shared_ptr<const MapDocument>& document, bool raw);
    // 表里显示的是不是这一版地图；页面看不见时会停在旧的一版，行号对不上。
    [[nodiscard]] bool Shows(int kind, const std::shared_ptr<const MapDocument>& document) const;

private:
    struct Table {
        std::weak_ptr<const MapDocument> document;
        std::vector<std::uint64_t> rows; // 每行显示内容的指纹
    };
    const QtProject::EditorProject& project_;
    std::array<Table, 4> tables_;
};

} // namespace War3Map::Modules
