#pragma once

// 说明文字里的 <编号,列名>：游戏第一次显示一个物体时，把它换成那个技能、科技或单位的数。
// 为了一个数，游戏要先把那个技能每一级的数据全读一遍；还留在物编文件里的技能读得很慢，级数多的图要多等好几秒。
// 这些数不会变，照游戏的写法先写成数字，显示出来一样，载入时就不用现查。

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::ObjectData::GameRead {

// 游戏只换这几个键里的，别的键照原样显示。
[[nodiscard]] bool ShowsNumbers(ObjectType type, std::string_view lowerKey);

// 引用的数是多少；不想换的那一处给空。
using QuotedNumber = std::function<std::optional<float>(const std::string& id, const std::string& column)>;
// 换好的文字。有一处写得不规整，或者换了会让留下的几处显示得不一样时，整段照旧。
[[nodiscard]] std::string WithNumbers(std::string_view text, const QuotedNumber& number);

} // namespace War3Map::ObjectData::GameRead
