#pragma once
// 服务表：编辑器的骨架部件各占一行，按稳定的 id 登记和取用。内置实现以 core 的名义登记，是默认值。
// 这一版只有登记、取用和只读导出；替换和 hook 的入口以后加在这张表上，所以“能不能替换、能不能 hook”先记在行里。
// 不依赖 Qt：界面相关的服务把接口放在各自的 Qt 库里，同样登记进这张表。

#include "War3MapCore/Types.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

// 谁可以把这项服务整块换掉。
enum class ServiceReplace : std::uint8_t {
    No,             // 不能换（内核语义，或者它本身只是一张登记表）
    RestrictedLua,  // 视图类：受限 Lua 就能换
    Unsafe,         // 流程类：只有危险层能换
    Native,         // 只能由原生函数表提供（渲染后端）
};

[[nodiscard]] std::string_view ServiceReplaceName(ServiceReplace replace);

struct ServiceRecord {
    std::string id;        // 按含义起名，如 shell.commands
    std::string contract;  // 契约版本，三段写满
    std::string provider = "core";
    // 今天由哪个类或登记表实现；只用于导出和文档。
    std::string implementation;
    ServiceReplace replace = ServiceReplace::No;
    bool hookable = false;
};

class ServiceTable {
public:
    struct Entry {
        ServiceRecord record;
        std::type_index type = typeid(void);
        void* instance = nullptr;
    };

    // 登记一项服务和它的实现。id 重复、契约版本不是三段数字、实现为空都拒绝。
    template <class T>
    [[nodiscard]] Status Register(ServiceRecord record, T* instance) {
        if (instance == nullptr)
            return Status::Failure("Plugins", "SERVICE_INSTANCE_MISSING", "服务“" + record.id + "”没有实现。");
        return Add(std::move(record), typeid(T), instance);
    }

    // 只登记一行：这项服务已经有自己的登记表或函数表，这里指过去，供导出和以后的挂点清单用。
    [[nodiscard]] Status Describe(ServiceRecord record) { return Add(std::move(record), typeid(void), nullptr); }

    // 按 id 取实现。没登记、只有描述、或者类型对不上都返回空。
    template <class T>
    [[nodiscard]] T* Resolve(std::string_view id) const {
        const Entry* entry = Find(id);
        if (entry == nullptr || entry->instance == nullptr || entry->type != std::type_index(typeid(T))) return nullptr;
        return static_cast<T*>(entry->instance);
    }

    [[nodiscard]] const Entry* Find(std::string_view id) const;
    // 按 id 排序，和登记先后无关。
    [[nodiscard]] std::span<const Entry> Entries() const noexcept { return entries_; }
    [[nodiscard]] std::size_t Size() const noexcept { return entries_.size(); }

private:
    [[nodiscard]] Status Add(ServiceRecord record, std::type_index type, void* instance);

    std::vector<Entry> entries_;
};

// 留在内核里、不许进服务表的东西（设计稿 §8.5 的七样）占着这些名字：插件的发现、确认与安全模式，保存前备份，
// 崩溃归属与账本，更新与签名，让作者看得见插件的界面，保存结果的核对与落盘，受保护的设置键。
// 表里登记不上这些 id，所以它们永远没有替换和 hook 的入口。
[[nodiscard]] bool IsKernelReservedServiceId(std::string_view id);
// 上面那条规则用的两份清单：整个留给内核的名字空间，和别的名字空间里留给内核的单个名字（连同子项）。
// 接口描述文件里的 reserved.json 要和它们一致，测试逐个对。
[[nodiscard]] std::span<const std::string_view> KernelReservedNamespaces();
[[nodiscard]] std::span<const std::string_view> KernelReservedItems();

// 服务 id 的写法：小写字母开头的若干段，用点隔开，段内只有小写字母、数字，段首之后可以有大写字母（camelCase）。
[[nodiscard]] bool IsValidServiceId(std::string_view id);

// 契约版本：三段写满，每段是不带前导零的数字；"1.0" 这种省略写法不收，免得同一个版本有两种写法。服务和插槽共用。
[[nodiscard]] bool IsValidContractVersion(std::string_view text);

// 只读导出：{"format":1,"services":[{id,contract,provider,implementation,replace,hookable,bound}]}，按 id 排序。
[[nodiscard]] std::string ServiceTableJson(const ServiceTable& table);

} // namespace War3Map::Plugins
