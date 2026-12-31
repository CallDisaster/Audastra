#pragma once

// SLK 优化里搬一个物体：物编文件里改过的值写进表格的一行和说明文件的一节，游戏读到的每一个值都不变。
// 写不进去的留在物编文件里；搬完照游戏的读法比一遍，有一处不一样就整个不搬。

#include "GameObjectReading.h"

#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::ObjectData::SlkText {

using SlkTables = std::vector<std::pair<std::string, RawSlkTable>>;

// 清空了的文字在表格里怎样写，照原版自己的：有的列写下划线，有的干脆没有这一格。
// 两样都没有的列，游戏碰到空的会出错退出，清空了的只能留在物编文件里。几个线程可以同时问。
class EmptyCells {
public:
    enum class Style { Never, Underscore, Missing };
    explicit EmptyCells(const SlkTables& tables) : tables_(&tables) {}
    [[nodiscard]] Style Of(std::size_t table, int x);

private:
    const SlkTables* tables_;
    std::mutex mutex_;
    std::map<std::pair<std::size_t, int>, Style> known_;
};

struct Conversion {
    std::vector<SlkRow> rows;                 // 与表格同序的一行；原来在那张表里没有的是空的
    std::map<std::string, ProfileEntry> keys; // 小写键 → 键名和等号后面的文字；文字空着的是去掉这个键
    std::vector<std::pair<const GameRead::OwnValue*, std::string>> kept; // 留在物编文件里的修改，和为什么写不进去
    std::vector<const GameRead::OwnValue*> unread;                       // 游戏不读的修改，不带过去
    std::string refused;                      // 有字：整个物体留在物编文件里，写的是为什么
};

// before 是自定义物体时，keys 是它的整节；是改过的原版物体时，只有要改的键。
[[nodiscard]] Conversion Convert(const GameRead::Object& before, EmptyCells& empty);
// 搬完以后游戏读到的物体；section 由调用方留着。
[[nodiscard]] GameRead::Object Converted(const GameRead::Object& before, const Conversion& conversion, GameRead::Section& section);

} // namespace War3Map::ObjectData::SlkText
