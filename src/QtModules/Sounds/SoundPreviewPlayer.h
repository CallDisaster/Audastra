#pragma once
#include <QObject>
#include <span>
#include <cstddef>

class QMediaPlayer;
class QAudioOutput;
class QBuffer;

namespace War3Map::Modules {
// 声音模块与资源选择器共用同一试听实现；调用者显式点击后才播放。
class SoundPreviewPlayer final : public QObject {
    Q_OBJECT
public:
    explicit SoundPreviewPlayer(QObject* parent = nullptr);
    ~SoundPreviewPlayer() override;
    bool PlayBytes(std::span<const std::byte> bytes, const QString& path);
    void PlayFile(const QString& path);
    void Stop();
signals:
    void Error(const QString& message);
private:
    void EnsurePlayer();
    // 第一次播放才建立：载入系统解码组件和枚举音频设备要半秒多，打开页面时不等它。
    QMediaPlayer* player_ = nullptr;
    QAudioOutput* output_ = nullptr;
    QBuffer* buffer_ = nullptr;
};
}
