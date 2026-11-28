// 材质面板的“细节集”页：[detail:名字] 的列表、新建、删除与 normal/orm/albedo/scale 编辑。
// 读写与类型页同一张表、同一个提交入口（WorldSurfaceMaterialPanel::Commit），每次是资源撤销栈上的一步。
#include "WorldSurfaceMaterialPanel.h"
#include "WorldSurfaceMaterialPanelShared.h"

#include "Icons/SvgIcons.h"
#include "WorldPanelWidgets.h"

#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSplitter>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <map>

namespace War3Map::Modules {
namespace {
using namespace MaterialPanel;
using Render::SurfaceMaterialKeyKind;
using Render::kSurfaceMaterialDetailKeys;

constexpr int kNameRole = Qt::UserRole;

std::vector<const Diagnostic*> DetailDiagnostics(const Services::SurfaceMaterialValidation& validation, std::string_view name) {
    static const std::vector<Diagnostic> none;
    const auto detail = std::find_if(validation.details.begin(), validation.details.end(), [&](const auto& item) { return item.name == name; });
    return TaggedDiagnostics(detail != validation.details.end() ? detail->diagnostics : none, validation.table,
        "[detail:" + std::string(name) + "]");
}
// 每套细节集被哪些类型的 detailSets 写着（按表中顺序）。
std::map<std::string, QStringList, std::less<>> DetailUsers(const Services::SurfaceMaterialTableDocument& document) {
    std::map<std::string, QStringList, std::less<>> users;
    for (const auto& section : document.Sections())
        for (const auto& name : Services::ResolveSurfaceMaterialDetails(section, {}).names)
            if (!name.empty() && !users[name].contains(Text(section.rawcode))) users[name].push_back(Text(section.rawcode));
    return users;
}
} // namespace

QWidget* WorldSurfaceMaterialPanel::BuildDetailPage() {
    auto* page = new QWidget; page->setObjectName(QStringLiteral("worldMaterialDetailPage")); page->setProperty("worldPanel", true);
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 8, 0, 0); column->setSpacing(8);
    auto* addRow = new QHBoxLayout; addRow->setSpacing(6);
    detailName_ = new QLineEdit(page); detailName_->setObjectName(QStringLiteral("worldMaterialDetailName"));
    detailName_->setPlaceholderText(tr("新细节集名字"));
    detailName_->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[A-Za-z0-9_.\\-]{1,64}")), detailName_));
    detailAdd_ = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/plus")), tr("新建"), page);
    detailAdd_->setObjectName(QStringLiteral("worldMaterialDetailAdd"));
    detailAdd_->setEnabled(false);
    addRow->addWidget(detailName_, 1); addRow->addWidget(detailAdd_);
    column->addLayout(addRow);
    connect(detailAdd_, &QPushButton::clicked, this, &WorldSurfaceMaterialPanel::AddDetailSet);
    connect(detailName_, &QLineEdit::returnPressed, this, &WorldSurfaceMaterialPanel::AddDetailSet);
    connect(detailName_, &QLineEdit::textChanged, this, [this](const QString& text) {
        detailAdd_->setEnabled(state_.has_value() && Render::SurfaceMaterialDetailName(text.toStdString()));
    });

    auto* split = new QSplitter(Qt::Vertical, page); split->setObjectName(QStringLiteral("worldMaterialDetailSplit"));
    split->setChildrenCollapsible(false);
    details_ = new QTreeWidget(split); details_->setObjectName(QStringLiteral("worldMaterialDetailSets"));
    details_->setColumnCount(3); details_->setHeaderLabels({tr("细节集"), tr("用到"), tr("问题")});
    details_->setRootIsDecorated(false); details_->setUniformRowHeights(true); details_->setAlternatingRowColors(true);
    details_->header()->setSectionResizeMode(QHeaderView::Interactive); details_->header()->setStretchLastSection(true);
    details_->setColumnWidth(0, 150); details_->setColumnWidth(1, 44);
    split->addWidget(details_);

    auto* scroll = new QScrollArea(split); scroll->setObjectName(QStringLiteral("worldMaterialDetailScroll"));
    scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    detailEditor_ = new QWidget; detailEditor_->setObjectName(QStringLiteral("worldMaterialDetailEditor"));
    detailEditor_->setProperty("worldPanel", true);
    auto* body = new QVBoxLayout(detailEditor_); body->setContentsMargins(0, 4, 0, 4); body->setSpacing(8);
    detailTitle_ = new QLabel(detailEditor_); detailTitle_->setObjectName(QStringLiteral("worldPanelTitle"));
    detailTitle_->setWordWrap(true); detailTitle_->setTextFormat(Qt::PlainText);
    detailMeta_ = new QLabel(detailEditor_); detailMeta_->setObjectName(QStringLiteral("worldPanelSubtitle"));
    detailMeta_->setWordWrap(true); detailMeta_->setTextFormat(Qt::PlainText);
    body->addWidget(detailTitle_); body->addWidget(detailMeta_);
    auto* grid = new QGridLayout; grid->setHorizontalSpacing(6); grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 1);
    for (std::size_t i = 0; i < kSurfaceMaterialDetailKeys.size(); ++i) {
        const auto& key = kSurfaceMaterialDetailKeys[i];
        FieldHandlers handlers;
        handlers.reset = [this, i] { SetDetailValue(currentDetail_, i, std::nullopt); };
        if (key.kind == SurfaceMaterialKeyKind::Image) {
            handlers.choose = [this, i] {
                if (currentDetail_.isEmpty()) return;
                // 写给打开选择器时的那一套（选择期间换了细节集也不会写错地方）。
                ChooseImage(detailFields_[i].path, [this, i, name = currentDetail_](const QString& value) {
                    QString path = value.trimmed(); path.replace(QLatin1Char('/'), QLatin1Char('\\'));
                    return SetDetailValue(name, i, path.isEmpty() ? std::nullopt : std::optional<QString>(path));
                });
            };
            handlers.import = [this, i] {
                const auto name = currentDetail_;
                if (name.isEmpty()) return;
                ImportImage(QString(), tr("导入细节集 %1 的%2").arg(name, Text(kSurfaceMaterialDetailKeys[i].label)),
                    [set = name.toStdString(), key = std::string(kSurfaceMaterialDetailKeys[i].name)](
                        Services::SurfaceMaterialTableDocument& document, const std::string& archive) {
                        return document.SetDetail(set, key, archive);
                    });
            };
        } else {
            handlers.commit = [this, i] { CommitDetailNumber(i); };
        }
        detailFields_[i] = BuildField(detailEditor_, grid, static_cast<int>(i), key, QStringLiteral("worldMaterialDetail"),
            std::move(handlers));
    }
    body->addLayout(grid);
    body->addWidget(WorldUi::SectionLabel(tr("问题"), detailEditor_));
    detailDiagnostics_ = new QListWidget(detailEditor_); detailDiagnostics_->setObjectName(QStringLiteral("worldMaterialDetailDiagnostics"));
    detailDiagnostics_->setWordWrap(true); detailDiagnostics_->setMinimumHeight(72);
    body->addWidget(detailDiagnostics_);
    detailRemove_ = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/trash-2")), tr("删除这套细节集"), detailEditor_);
    detailRemove_->setObjectName(QStringLiteral("worldMaterialDetailRemove"));
    connect(detailRemove_, &QPushButton::clicked, this, &WorldSurfaceMaterialPanel::RemoveCurrentDetailSet);
    body->addWidget(detailRemove_, 0, Qt::AlignLeft);
    body->addStretch(1);
    scroll->setWidget(detailEditor_);
    split->addWidget(scroll);
    split->setStretchFactor(0, 2); split->setStretchFactor(1, 3);
    column->addWidget(split, 1);
    connect(details_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        if (syncing_ || !item) return;
        currentDetail_ = item->data(0, kNameRole).toString();
        message_->hide();
        ShowDetailSet();
    });
    return page;
}

std::optional<Services::SurfaceMaterialDetailSet> WorldSurfaceMaterialPanel::CurrentDetail() const {
    if (!state_ || currentDetail_.isEmpty()) return std::nullopt;
    return state_->document.DetailSet(currentDetail_.toStdString());
}

void WorldSurfaceMaterialPanel::RebuildDetailList() {
    const bool wasSyncing = syncing_;
    syncing_ = true;
    details_->clear();
    detailAdd_->setEnabled(state_.has_value() && Render::SurfaceMaterialDetailName(detailName_->text().toStdString()));
    if (state_) {
        const auto sets = state_->document.DetailSets();
        const auto users = DetailUsers(state_->document);
        // 当前选的那套不在了（删了或撤销了新建）时选第一套。
        if (std::none_of(sets.begin(), sets.end(), [&](const auto& set) { return Text(set.name) == currentDetail_; }))
            currentDetail_ = sets.empty() ? QString() : Text(sets.front().name);
        QTreeWidgetItem* selected = nullptr;
        for (const auto& set : sets) {
            auto* item = new QTreeWidgetItem(details_);
            const auto name = Text(set.name);
            item->setText(0, name);
            item->setData(0, kNameRole, name);
            const auto found = users.find(set.name);
            const auto count = found != users.end() ? found->second.size() : 0;
            item->setData(1, Qt::DisplayRole, static_cast<qulonglong>(count));
            item->setToolTip(1, found != users.end() ? found->second.join(QStringLiteral("、")) : tr("没有类型用到"));
            std::size_t errors = 0;
            item->setText(2, validation_ ? ProblemText(DetailDiagnostics(*validation_, set.name), &errors) : tr("校验中"));
            if (errors) item->setIcon(2, UiKit::SvgIcon(QStringLiteral("lucide/circle-x")));
            if (name == currentDetail_) selected = item;
        }
        if (selected) details_->setCurrentItem(selected);
    }
    syncing_ = wasSyncing;
}

void WorldSurfaceMaterialPanel::ShowDetailSet() {
    const bool wasSyncing = syncing_;
    syncing_ = true;
    const auto set = CurrentDetail();
    detailEditor_->setEnabled(set.has_value());
    detailTitle_->setText(currentDetail_.isEmpty() ? tr("未选择细节集") : QStringLiteral("[detail:%1]").arg(currentDetail_));
    QStringList meta;
    if (set) {
        const auto users = state_->document.DetailSetUsers(set->name);
        QStringList codes;
        for (const auto& code : users) codes.push_back(Text(code));
        meta.push_back(codes.isEmpty() ? tr("没有类型用到") : tr("用到它的类型：%1").arg(codes.join(QStringLiteral("、"))));
        meta.push_back(set->headers > 1 ? tr("表中 %1 节（合并）").arg(set->headers) : tr("表中第 %1 行").arg(set->line));
        if (!set->unknownKeys.empty()) {
            QStringList keys;
            for (const auto& key : set->unknownKeys) keys.push_back(Text(key));
            meta.push_back(tr("未知键：%1").arg(keys.join(QStringLiteral("、"))));
        }
    }
    detailMeta_->setText(meta.join(QStringLiteral(" · ")));
    for (std::size_t i = 0; i < kSurfaceMaterialDetailKeys.size(); ++i)
        ShowField(detailFields_[i], kSurfaceMaterialDetailKeys[i], set ? set->values[i] : std::optional<std::string>{},
            set && set->invalid[i]);
    detailRemove_->setEnabled(set.has_value());
    detailDiagnostics_->clear();
    if (set) {
        if (!validation_) detailDiagnostics_->addItem(tr("校验中…"));
        else ShowDiagnosticItems(detailDiagnostics_, DetailDiagnostics(*validation_, set->name));
    }
    syncing_ = wasSyncing;
}

bool WorldSurfaceMaterialPanel::SetDetailValue(QString name, std::size_t key, const std::optional<QString>& value) {
    if (name.isEmpty()) return false;
    const auto keyName = std::string(kSurfaceMaterialDetailKeys[key].name);
    const auto set = name.toStdString();
    const auto label = Text(kSurfaceMaterialDetailKeys[key].label);
    return Commit(QString(), value ? tr("修改细节集 %1 的%2").arg(name, label) : tr("删去细节集 %1 的%2").arg(name, label),
        [&](Services::SurfaceMaterialTableDocument& document) {
            return value ? document.SetDetail(set, keyName, value->toStdString()) : document.UnsetDetail(set, keyName);
        });
}

void WorldSurfaceMaterialPanel::CommitDetailNumber(std::size_t key) {
    if (syncing_ || !detailFields_[key].spin) return;
    const auto set = CurrentDetail();
    const double number = detailFields_[key].spin->value();
    if (!set || SameNumber(kSurfaceMaterialDetailKeys[key], number, set->values[key])) { ShowDetailSet(); return; }
    SetDetailValue(currentDetail_, key, QString::number(number, 'g', 6));
}

void WorldSurfaceMaterialPanel::AddDetailSet() {
    const auto name = detailName_->text().trimmed();
    if (name.isEmpty() || !state_) return;
    // 先记成当前细节集：提交后重读时列表直接选中它。
    const auto previous = currentDetail_;
    currentDetail_ = name;
    if (!Commit(QString(), tr("新建细节集 %1").arg(name),
            [&](Services::SurfaceMaterialTableDocument& document) { return document.AddDetailSet(name.toStdString()); })) {
        currentDetail_ = previous;
        RebuildDetailList(); ShowDetailSet();
        return;
    }
    detailName_->clear();
    RebuildDetailList(); ShowDetailSet();
}

void WorldSurfaceMaterialPanel::RemoveCurrentDetailSet() {
    if (!CurrentDetail()) return;
    const auto name = currentDetail_.toStdString();
    // 还写在某些类型的 detailSets 里时表文档拒绝并列出这些类型（显示在面板底部）。
    Commit(QString(), tr("删除细节集 %1").arg(currentDetail_),
        [&](Services::SurfaceMaterialTableDocument& document) { return document.RemoveDetailSet(name); });
}
} // namespace War3Map::Modules
