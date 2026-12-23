#include "MapEntityRows.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"

#include <QItemSelectionModel>
#include <QSignalBlocker>
#include <QTableWidget>

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <numbers>
#include <unordered_map>

namespace War3Map::Modules {
namespace {

QString Value(float number) { return QString::number(number, 'g', 8); }

QString DefaultOrValue(std::int32_t number) {
    return number == -1 ? QObject::tr("默认") : QString::number(number);
}

QString Degrees(float radians) {
    // 表格只格式化显示；未提交编辑时保留来源中的原始 float 位。
    const double degrees = static_cast<double>(radians) * (180.0 / std::numbers::pi);
    QString text = QString::number(std::abs(degrees) < 0.0005 ? 0.0 : degrees, 'f', 3);
    while (text.endsWith(QLatin1Char('0'))) text.chop(1);
    if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    return text;
}

QString PlayerName(const MapDocument& snapshot, std::int32_t owner) {
    QString label;
    if (snapshot.Settings()) {
        const auto& players = snapshot.Settings()->players;
        const auto player = std::find_if(players.begin(), players.end(),
            [owner](const auto& value) { return value.number == owner; });
        if (player != players.end() && !player->name.empty()) {
            const auto resolved = snapshot.ResolveString(player->name);
            label = QString::fromUtf8(resolved.Succeeded() && resolved.value ? *resolved.value : player->name);
        }
    }
    if (!label.isEmpty()) return QObject::tr("%1（玩家 %2）").arg(label).arg(static_cast<qint64>(owner) + 1);
    if (owner >= 0 && owner < 12) return QObject::tr("玩家 %1").arg(owner + 1);
    // 当前放置格式对应经典 12 玩家；中立编号与脚本生成器保持一致。
    if (owner == 12) return QObject::tr("中立敌对");
    if (owner == 15) return QObject::tr("中立被动");
    return QObject::tr("玩家 ID %1").arg(owner);
}

// 一行显示内容的指纹：两次相同就不用重填。
class Digest {
public:
    void Add(std::uint64_t field) {
        value_ = (value_ ^ field) + 0x9E3779B97F4A7C15ull;
        value_ = (value_ ^ (value_ >> 30)) * 0xBF58476D1CE4E5B9ull;
        value_ = (value_ ^ (value_ >> 27)) * 0x94D049BB133111EBull;
        value_ ^= value_ >> 31;
    }
    void Add(std::int32_t field) { Add(std::uint64_t{static_cast<std::uint32_t>(field)}); }
    void Add(float field) { Add(std::uint64_t{std::bit_cast<std::uint32_t>(field)}); }
    void Add(std::string_view text) { Add(std::uint64_t{std::hash<std::string_view>{}(text)}); }
    void Add(const QString& text) { Add(static_cast<std::uint64_t>(qHash(text))); }
    void Add(std::initializer_list<float> fields) { for (const float field : fields) Add(field); }
    [[nodiscard]] std::uint64_t Value() const { return value_; }

private:
    std::uint64_t value_ = 0;
};

// 同一种物体、同一个玩家的名字只解析一次，几万行里通常只有几百种。
struct TypeName {
    ObjectPresentation shown;
    QString id;
    std::uint64_t digest = 0;
};
struct OwnerName {
    QString text;
    std::uint64_t digest = 0;
};

// 一张表：有几行、每行的指纹、要重填时每行写什么。
struct Rows {
    std::size_t count = 0;
    std::function<std::uint64_t(std::size_t)> digest;
    std::function<void(QTableWidget&, int)> fill;
};

void SetCells(QTableWidget& table, int row, const QStringList& cells) {
    for (int column = 0; column < cells.size(); ++column) table.setItem(row, column, new QTableWidgetItem(cells[column]));
}

void DescribeType(QTableWidgetItem& item, const TypeName& type) {
    item.setData(Qt::UserRole, type.id);
    item.setData(Qt::UserRole + 1, type.shown.iconPath);
    auto tip = type.shown.issue.isEmpty() ? QObject::tr("对象 ID：%1").arg(type.id) : QObject::tr("对象 ID：%1\n%2").arg(type.id, type.shown.issue);
    if (!type.shown.nameReference.isEmpty()) tip += QObject::tr("\n名称引用：%1").arg(type.shown.nameReference);
    item.setToolTip(tip);
}

} // namespace

void MapEntityRows::Show(QTableWidget& table, int kind, const std::shared_ptr<const MapDocument>& document, bool raw) {
    const auto& map = *document;
    std::unordered_map<std::string_view, TypeName> types;
    std::unordered_map<std::int32_t, OwnerName> owners;
    const auto typeOf = [&](const std::string& rawcode) -> const TypeName& {
        const auto [found, added] = types.try_emplace(rawcode);
        if (added) {
            using ObjectData::ObjectType;
            auto& type = found->second;
            type.shown = kind == 0 ? PlacementPresentation(project_, map, rawcode, ObjectType::Unit, ObjectType::Item)
                                   : PlacementPresentation(project_, map, rawcode, ObjectType::Doodad, ObjectType::Destructable);
            type.id = QString::fromUtf8(rawcode);
            Digest digest;
            for (const auto* text : {&type.id, &type.shown.name, &type.shown.iconPath, &type.shown.issue, &type.shown.nameReference}) digest.Add(*text);
            type.digest = digest.Value();
        }
        return found->second;
    };
    const auto titleOf = [raw](const TypeName& type) {
        return raw || type.shown.name == type.id ? type.id : QObject::tr("%1  ·  %2").arg(type.shown.name, type.id);
    };
    const auto ownerOf = [&](std::int32_t owner) -> const OwnerName& {
        const auto [found, added] = owners.try_emplace(owner);
        if (added) {
            found->second.text = raw ? QString::number(owner) : PlayerName(map, owner);
            Digest digest;
            digest.Add(found->second.text);
            found->second.digest = digest.Value();
        }
        return found->second;
    };

    Rows rows;
    if (kind == 0 && map.Units()) {
        const auto& units = map.Units()->units;
        rows = {units.size(), [&](std::size_t index) {
            const auto& unit = units[index];
            Digest digest;
            digest.Add(typeOf(unit.rawcode).digest);
            digest.Add(ownerOf(unit.owner).digest);
            digest.Add({unit.position[0], unit.position[1], unit.position[2], unit.rotation});
            for (const auto field : {unit.owner, unit.hitPoints, unit.mana, unit.gold}) digest.Add(field);
            return digest.Value();
        }, [&](QTableWidget& target, int row) {
            const auto& unit = units[static_cast<std::size_t>(row)];
            const auto& type = typeOf(unit.rawcode);
            SetCells(target, row, {titleOf(type), ownerOf(unit.owner).text, Value(unit.position[0]), Value(unit.position[1]), Value(unit.position[2]),
                Degrees(unit.rotation), DefaultOrValue(unit.hitPoints), DefaultOrValue(unit.mana), QString::number(unit.gold)});
            if (!type.id.isEmpty()) DescribeType(*target.item(row, 0), type);
            target.item(row, 1)->setData(Qt::UserRole, QString::number(unit.owner));
            target.item(row, 1)->setToolTip(QObject::tr("玩家 ID（从 0 开始）：%1").arg(unit.owner));
        }};
    } else if (kind == 1 && map.Doodads()) {
        const auto& doodads = map.Doodads()->doodads;
        rows = {doodads.size(), [&](std::size_t index) {
            const auto& doodad = doodads[index];
            Digest digest;
            digest.Add(typeOf(doodad.rawcode).digest);
            digest.Add({doodad.position[0], doodad.position[1], doodad.position[2], doodad.rotation});
            for (const auto field : {doodad.variation, std::int32_t{doodad.lifePercent}}) digest.Add(field);
            return digest.Value();
        }, [&](QTableWidget& target, int row) {
            const auto& doodad = doodads[static_cast<std::size_t>(row)];
            const auto& type = typeOf(doodad.rawcode);
            SetCells(target, row, {titleOf(type), QString::number(doodad.variation), Value(doodad.position[0]), Value(doodad.position[1]),
                Value(doodad.position[2]), Degrees(doodad.rotation), QString::number(doodad.lifePercent)});
            if (!type.id.isEmpty()) DescribeType(*target.item(row, 0), type);
        }};
    } else if (kind == 2 && map.Regions()) {
        const auto& regions = map.Regions()->entries;
        rows = {regions.size(), [&](std::size_t index) {
            const auto& region = regions[index];
            Digest digest;
            digest.Add({region.left, region.bottom, region.right, region.top});
            digest.Add(std::string_view(region.name));
            digest.Add(std::string_view(region.ambientSound));
            digest.Add(std::string_view(reinterpret_cast<const char*>(region.weatherId.data()), region.weatherId.size()));
            digest.Add(std::string_view(reinterpret_cast<const char*>(region.colorBgra.data()), 3));
            return digest.Value();
        }, [&](QTableWidget& target, int row) {
            const auto& region = regions[static_cast<std::size_t>(row)];
            SetCells(target, row, {QString::fromUtf8(region.name), Value(region.left), Value(region.bottom),
                Value(region.right), Value(region.top), QString::fromUtf8(region.ambientSound),
                std::ranges::all_of(region.weatherId, [](auto byte) { return byte == std::byte{}; })
                    ? QString{} : QString::fromLatin1(reinterpret_cast<const char*>(region.weatherId.data()), 4),
                QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(region.colorBgra.data()), 3).toHex())});
        }};
    } else if (kind == 3 && map.Cameras()) {
        const auto& cameras = map.Cameras()->entries;
        const auto fields = [](const MapData::CameraRecord& camera) {
            return std::array{camera.targetX, camera.targetY, camera.zOffset, camera.rotation, camera.angleOfAttack, camera.targetDistance, camera.roll,
                camera.fieldOfView, camera.farClippingPlane, camera.nearClippingPlane};
        };
        rows = {cameras.size(), [&, fields](std::size_t index) {
            Digest digest;
            digest.Add(std::string_view(cameras[index].name));
            for (const float field : fields(cameras[index])) digest.Add(field);
            return digest.Value();
        }, [&, fields](QTableWidget& target, int row) {
            const auto& camera = cameras[static_cast<std::size_t>(row)];
            QStringList cells{QString::fromUtf8(camera.name)};
            for (const float field : fields(camera)) cells << Value(field);
            SetCells(target, row, cells);
        }};
    }

    auto& shown = tables_[static_cast<std::size_t>(kind)];
    auto& old = shown.rows;
    std::vector<std::uint64_t> next(rows.count);
    for (std::size_t i = 0; i < next.size(); ++i) {
        Digest digest;
        digest.Add(rows.digest(i));
        digest.Add(std::int32_t{raw});
        next[i] = digest.Value();
    }
    auto* model = table.model();
    const int selected = table.currentRow();
    const bool hadSelection = table.selectionModel()->hasSelection();
    // 头尾相同的行不动，只在中间插入或删除多出来的几行；中间剩下的原地重填。
    std::size_t from = 0, inserted = 0;
    if (old.size() != next.size()) {
        const auto common = (std::min)(old.size(), next.size());
        std::size_t head = 0, tail = 0;
        while (head < common && old[head] == next[head]) ++head;
        while (tail < common - head && old[old.size() - 1 - tail] == next[next.size() - 1 - tail]) ++tail;
        from = common - tail;
        const auto at = old.begin() + static_cast<std::ptrdiff_t>(from);
        if (const auto removed = old.size() - common) {
            model->removeRows(static_cast<int>(from), static_cast<int>(removed));
            old.erase(at, at + static_cast<std::ptrdiff_t>(removed));
        } else {
            inserted = next.size() - common;
            model->insertRows(static_cast<int>(from), static_cast<int>(inserted));
            old.insert(at, inserted, 0);
        }
    }
    int first = -1, last = -1;
    {
        // 逐格通知会让 Qt 一次次重启排版的定时器，几万行要十几秒；填完再一起通知。
        const QSignalBlocker quiet(model);
        for (std::size_t i = 0; i < next.size(); ++i) {
            if (old[i] == next[i] && (i < from || i >= from + inserted)) continue;
            last = static_cast<int>(i);
            if (first < 0) first = last;
            rows.fill(table, last);
        }
    }
    if (first >= 0) emit model->dataChanged(model->index(first, 0), model->index(last, table.columnCount() - 1));
    old = std::move(next);
    shown.document = document;
    if (hadSelection && !table.selectionModel()->hasSelection() && selected >= 0 && selected < table.rowCount()) table.selectRow(selected);
}

bool MapEntityRows::Shows(int kind, const std::shared_ptr<const MapDocument>& document) const {
    return tables_[static_cast<std::size_t>(kind)].document.lock() == document;
}

} // namespace War3Map::Modules
