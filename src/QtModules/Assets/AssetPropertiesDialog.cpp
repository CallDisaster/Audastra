#include "AssetPropertiesDialog.h"

#include "AssetUsageList.h"
#include "AssetsDetail.h"
#include "EditorProject.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

namespace War3Map::Modules {

AssetPropertiesDialog::AssetPropertiesDialog(const QtProject::EditorProject& project, const QtProject::AssetEntry& entry,
    std::function<QString(const QString&)> check, const QString& disabledIconState, QWidget* parent)
    : QDialog(parent), original_(AssetsDetail::Normalized(entry.path)), fileName_(AssetsDetail::FileName(entry.path)),
      standardFolder_(project.campaignScope_ ? "war3campaignImported\\" : "war3mapImported\\"), check_(std::move(check)) {
    const bool directorySource = project.directorySnapshot_ && !project.archiveSession_;
    const bool campaignSource = project.campaignScope_ != nullptr;
    setObjectName("assetPropertiesDialog");
    setWindowTitle(tr("导入文件属性"));
    setMinimumWidth(520);
    resize(640, 560);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* form = new QFormLayout;
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);
    form->addRow(tr("文件名："), new QLabel(fileName_, this));
    form->addRow(tr("类型："), new QLabel(AssetsDetail::TypeText(fileName_), this));
    form->addRow(tr("大小："), new QLabel(AssetsDetail::SizeText(entry.size), this));
    auto* source = new QLabel(entry.ownedPayload ? tr("工程草稿 · 内容保存在工程中") : entry.Pending() ? tr("待导入 · %1").arg(entry.diskPath)
        : directorySource ? tr("目录快照（原路径 %1）").arg(entry.originalPath)
        : campaignSource ? tr("战役归档（原路径 %1）").arg(entry.originalPath)
        : entry.originalPath == entry.path ? tr("地图归档") : tr("地图归档（原路径 %1，保存时移动）").arg(entry.originalPath), this);
    source->setObjectName("assetSource");
    source->setWordWrap(true);
    source->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("来源："), source);
    if (!disabledIconState.isEmpty()) {
        auto* icon = new QLabel(disabledIconState, this);
        icon->setObjectName("assetDisabledIconState");
        icon->setWordWrap(true);
        form->addRow(tr("暂停图标："), icon);
    }
    layout->addLayout(form);

    // 使用当前文档作用域的原版默认目录。
    custom_ = new QCheckBox(tr("使用自定义路径"), this);
    custom_->setObjectName("assetCustomPath");
    const bool standard = original_.compare(standardFolder_ + fileName_, Qt::CaseInsensitive) == 0;
    custom_->setChecked(!standard);
    layout->addWidget(custom_);
    path_ = new QLineEdit(original_, this);
    path_->setObjectName("assetPathEdit");
    path_->setEnabled(custom_->isChecked());
    path_->setToolTip(tr("归档内的完整路径，文件夹用 \\ 分隔。例如 ReplaceableTextures\\CommandButtons\\BTNHero.blp"));
    layout->addWidget(path_);
    problem_ = new QLabel(this);
    problem_->setObjectName("assetPathProblem");
    problem_->setWordWrap(true);
    layout->addWidget(problem_);

    auto* title = new QLabel(this);
    title->setObjectName("assetUsagesTitle");
    layout->addWidget(title);
    usages_ = new AssetUsageList(project, entry.path, this);
    layout->addWidget(usages_, 1);
    const auto count = [this, title] { title->setText(tr("用到它的地方（%1）").arg(usages_->Count())); };
    count();
    connect(usages_, &AssetUsageList::CountChanged, this, count);
    connect(usages_, &AssetUsageList::Opened, this, [this](const Shell::NavigationTarget& target) {
        // 路径改了一半就去别处：能用的改动照按“确定”算，不能用的先留在这里改好。
        const bool changed = Path() != original_;
        if (changed && !buttons_->button(QDialogButtonBox::Ok)->isEnabled()) { path_->setFocus(); return; }
        target_ = target;
        done(changed ? QDialog::Accepted : QDialog::Rejected);
    });

    buttons_ = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (auto* ok = buttons_->button(QDialogButtonBox::Ok)) {
        ok->setObjectName(QStringLiteral("primaryButton"));
        ok->setText(tr("确定"));
        ok->style()->unpolish(ok);
        ok->style()->polish(ok);
    }
    if (auto* cancel = buttons_->button(QDialogButtonBox::Cancel)) cancel->setText(tr("取消"));
    layout->addWidget(buttons_);

    connect(custom_, &QCheckBox::toggled, this, [this](bool checked) {
        path_->setEnabled(checked);
        if (!checked) path_->setText(standardFolder_ + fileName_);
        Validate();
    });
    connect(path_, &QLineEdit::textChanged, this, &AssetPropertiesDialog::Validate);
    connect(buttons_, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
    Validate();
}

void AssetPropertiesDialog::FocusUsages() {
    usages_->setFocus();
    if (auto* first = usages_->topLevelItem(0)) usages_->setCurrentItem(first);
}

QString AssetPropertiesDialog::Path() const {
    return AssetsDetail::Normalized(path_->text().trimmed());
}

void AssetPropertiesDialog::Validate() {
    const QString path = Path();
    const QString problem = path.compare(original_, Qt::CaseSensitive) == 0 ? QString{} : check_(path);
    problem_->setText(problem);
    problem_->setVisible(!problem.isEmpty());
    buttons_->button(QDialogButtonBox::Ok)->setEnabled(problem.isEmpty());
}

} // namespace War3Map::Modules
