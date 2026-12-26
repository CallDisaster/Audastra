#include "WorldPlacementLookPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QRandomGenerator>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace War3Map::Modules {

WorldPlacementLookPanel::WorldPlacementLookPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("worldPlaceLook"));
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0); column->setSpacing(8);
    auto* row = new QHBoxLayout;
    row->setSpacing(8);
    auto* label = new QLabel(tr("变化"), this);
    label->setObjectName(QStringLiteral("worldFieldLabel"));
    variation_ = new QComboBox(this);
    variation_->setObjectName(QStringLiteral("worldPlaceVariation"));
    row->addWidget(label); row->addWidget(variation_, 1);
    column->addLayout(row);
    const auto option = [&](const QString& text, const char* name, const char* key) {
        auto* box = new QCheckBox(text, this);
        box->setObjectName(QLatin1String(name));
        box->setChecked(QSettings().value(QLatin1String(key), true).toBool());
        column->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this, box, key](bool on) {
            QSettings().setValue(QLatin1String(key), on);
            // 关掉随机变化以后一直放眼前这一种
            if (box == randomVariation_) picked_ = on ? std::nullopt : std::optional(look_.variation);
            Choose();
            emit Changed();
        });
        return box;
    };
    randomVariation_ = option(tr("放置随机变化"), "worldPlaceRandomVariation", "world/place/randomVariation");
    randomFacing_ = option(tr("随机旋转"), "worldPlaceRandomFacing", "world/place/randomFacing");
    randomScale_ = option(tr("随机比例"), "worldPlaceRandomScale", "world/place/randomScale");
    connect(variation_, &QComboBox::activated, this, [this](int index) {
        if (index < 0) return;
        picked_ = static_cast<std::uint32_t>(index);
        Choose();
        emit Changed();
    });
    variation_->addItem(QStringLiteral("0"));
    Start();
}

void WorldPlacementLookPanel::Start() {
    seed_ = QRandomGenerator::global()->generate64();
    picked_ = randomVariation_->isChecked() ? std::nullopt : std::optional<std::uint32_t>(0);
    Choose();
}

void WorldPlacementLookPanel::SetType(const Services::PlacementTypePose& pose) {
    if (pose == pose_) return;
    pose_ = pose;
    {
        const QSignalBlocker blocker(variation_);
        variation_->clear();
        for (std::uint32_t variation = 0; variation < pose.variations; ++variation) variation_->addItem(QString::number(variation));
    }
    const bool several = pose.variations > 1;
    const auto usable = [](QWidget* field, bool on, const QString& reason) { field->setEnabled(on); field->setToolTip(on ? QString() : reason); };
    usable(variation_, several, tr("这种物体只有一种变化"));
    usable(randomVariation_, several, tr("这种物体只有一种变化"));
    usable(randomFacing_, !pose.fixedFacing, tr("物编里写了固定旋转"));
    usable(randomScale_, pose.randomScale, tr("物编不允许这种物体随机比例"));
    Choose();
}

void WorldPlacementLookPanel::Next() {
    seed_ = QRandomGenerator::global()->generate64();
    if (randomVariation_->isChecked()) picked_.reset();
    Choose();
}

void WorldPlacementLookPanel::Choose() {
    look_ = Services::ChoosePlacementLook(pose_, {!picked_, randomFacing_->isChecked(), randomScale_->isChecked()},
        picked_.value_or(0), seed_);
    const QSignalBlocker blocker(variation_);
    variation_->setCurrentIndex(static_cast<int>(look_.variation));
}

} // namespace War3Map::Modules
