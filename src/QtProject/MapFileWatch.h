#pragma once

#include "War3MapCore/IO/SharedFile.h"
#include "War3MapCore/MapArchiveSession.h"

#include <QObject>

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace War3Map { class ProjectSaveControl; }

namespace War3Map::QtProject {

// 盯着打开着的地图文件：别的程序存过它，或者把它移走了，就说一声。打开的图整份在内存里，文件变了不影响接着编辑。
// 后台线程每秒看一眼大小和时间，不打开文件，也就不挡着别人存；变了，又停下来不再变，才开着读一遍，比内容。
// 内容真的不一样才算变了。网络上的、可移动盘上的一样管用。
class MapFileWatch final : public QObject {
    Q_OBJECT

public:
    struct Opened {
        std::filesystem::path path;
        std::string sha256;                 // 打开（或保存后）时的内容；空着是不知道，大小或时间变了就算变了
        std::optional<IO::FileStamp> stamp; // 那时文件的大小和时间
        bool operator==(const Opened&) const = default;
    };

    explicit MapFileWatch(QObject* parent = nullptr);
    ~MapFileWatch() override;

    // 从现在起盯着它，路径为空就不盯了。和正盯着的一样时什么也不做，看到过的变化还算数。
    void Follow(Opened opened);
    // 不等下一秒，现在就看：窗口又到前面来的时候用。
    void Poke();
    [[nodiscard]] bool Watching() const noexcept { return !opened_.path.empty(); }
    // 最近一次说出来的情形，只会是 Opened、Changed、Missing。
    [[nodiscard]] SourceFileState State() const noexcept { return state_; }
    // 正在保存或打开时为真：那是自己在换文件，看到了什么等它结束再说。在界面线程里问。
    std::function<bool()> paused;

signals:
    // 有了新的情形：内容变了（再变一次就再说一次）、文件没了，或者又成了打开时的样子。
    void Changed();

private:
    void Run(std::stop_token stop);
    void Tell();

    std::mutex mutex_; // 保护下面五项；opened_ 只有界面线程改，在那里读不用锁
    std::condition_variable_any wake_;
    Opened opened_;
    std::uint64_t round_ = 0; // 换一次要盯的文件加一；只有界面线程改它
    bool poked_ = false;
    std::shared_ptr<ProjectSaveControl> looking_; // 这一眼正在读内容，换了文件就不用读完

    std::optional<SourceFileState> news_; // 看到了还没说的
    bool telling_ = false;
    SourceFileState state_ = SourceFileState::Opened;
    std::jthread worker_;
};

} // namespace War3Map::QtProject
