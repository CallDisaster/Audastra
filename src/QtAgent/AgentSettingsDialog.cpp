#include "AgentSettingsDialog.h"
#include "AgentSettingsStore.h"
#include "CredentialStore.h"
#include "ExternalMcpManager.h"
#include "ProviderCatalog.h"

#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Theme/ThemeManager.h"
#include "War3MapCore/Services/ToolTitles.h"
#include "Widgets/SearchField.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

namespace War3Map::Agent {
namespace {

QLabel* Text(const QString& text, QWidget* parent = nullptr, bool muted = false) {
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    auto sizePolicy = label->sizePolicy();
    sizePolicy.setHorizontalPolicy(QSizePolicy::Ignored);
    label->setSizePolicy(sizePolicy);
    if (muted) {
        auto palette = label->palette();
        palette.setColor(QPalette::WindowText, palette.color(QPalette::PlaceholderText));
        label->setPalette(palette);
    }
    return label;
}

QWidget* Page(const QString& heading, const QString& description, QVBoxLayout*& layout) {
    auto* page = new QWidget;
    layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    auto* title = Text(heading);
    auto font = title->font();
    font.setPointSize(font.pointSize() + 4);
    font.setBold(true);
    title->setFont(font);
    layout->addWidget(title);
    if (!description.isEmpty()) layout->addWidget(Text(description, nullptr, true));
    auto* divider = new QFrame;
    divider->setObjectName(QStringLiteral("agentSettingsDivider"));
    divider->setFixedHeight(1);
    layout->addWidget(divider);
    return page;
}

QLineEdit* Edit(const QString& name, const QString& placeholder = {}) {
    auto* edit = new QLineEdit;
    edit->setObjectName(name);
    edit->setPlaceholderText(placeholder);
    edit->setMaxLength(16384);
    return edit;
}

QLineEdit* Tokens(const QString& name) {
    auto* edit = Edit(name, QStringLiteral("自动"));
    edit->setMaximumWidth(180);
    edit->setMaxLength(15);
    edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-9]{0,15}")), edit));
    edit->setToolTip(QStringLiteral("填写整数 tokens；留空使用站点或目录默认值，都未知时采用 262144。"));
    return edit;
}

QPushButton* Button(const QString& text, const QString& name = {}) {
    auto* button = new QPushButton(text);
    button->setObjectName(name);
    button->setAutoDefault(false);
    return button;
}

// 密钥取值列：编辑时按密码显示，不回填已保存的内容；输入的取值直接交出去，不经过表格数据。
class SecretValueDelegate final : public QStyledItemDelegate {
public:
    SecretValueDelegate(QObject* parent, std::function<void(int, const QString&)> entered)
        : QStyledItemDelegate(parent), entered_(std::move(entered)) {}

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex&) const override {
        auto* edit = new QLineEdit(parent);
        edit->setEchoMode(QLineEdit::Password);
        edit->setMaxLength(16384);
        edit->setFrame(false);
        return edit;
    }
    void setEditorData(QWidget*, const QModelIndex&) const override {}
    void setModelData(QWidget* editor, QAbstractItemModel*, const QModelIndex& index) const override {
        const auto value = static_cast<QLineEdit*>(editor)->text();
        if (!value.isEmpty()) entered_(index.row(), value);
    }

private:
    std::function<void(int, const QString&)> entered_;
};

QString DefaultBase(const QString& protocol) {
    if (protocol == QStringLiteral("anthropic")) return QStringLiteral("https://api.anthropic.com/v1");
    if (protocol == QStringLiteral("gemini")) return QStringLiteral("https://generativelanguage.googleapis.com/v1beta");
    return QStringLiteral("https://api.openai.com/v1");
}

const QString kMcpCredentialPrefix = QStringLiteral("forge/external-mcp/");

// 设置里仍指着的全部 MCP 凭据，包括读不通、原样留着的条目；后者的内容不可信，只认本编辑器写的引用。
QStringList McpReferences(const AgentSettings& settings) {
    QStringList references;
    const auto add = [&references](const QString& reference) { if (!reference.isEmpty()) references.push_back(reference); };
    for (const auto& server : settings.externalMcpServers) {
        add(server.credentialRef);
        for (const auto& extra : server.extraSecrets) add(extra.credentialRef);
    }
    const auto addOwned = [&add](const QJsonObject& object) {
        const auto reference = object.value(QStringLiteral("credential_ref")).toString();
        if (reference.startsWith(kMcpCredentialPrefix)) add(reference);
    };
    for (const auto& rejected : settings.rejectedExternalMcpServers) {
        const auto source = rejected.source.toObject();
        addOwned(source);
        for (const auto& extra : source.value(QStringLiteral("extra_credentials")).toArray()) addOwned(extra.toObject());
    }
    return references;
}

} // namespace

class AgentSettingsDialog::Impl {
public:
    explicit Impl(AgentSettingsDialog* owner, const AgentSettings& initial)
        : dialog(owner), settings(initial), original(initial), credentials(std::make_unique<CredentialStore>()), credentialStore(credentials.get()) {
        Build();
    }

    ProviderSettings* CurrentProvider() {
        return providerIndex >= 0 && providerIndex < settings.providers.size() ? &settings.providers[providerIndex] : nullptr;
    }

    ModelSettings* CurrentModel() {
        auto* provider = CurrentProvider();
        return provider != nullptr && modelIndex >= 0 && modelIndex < provider->models.size() ? &provider->models[modelIndex] : nullptr;
    }

    void Message(const QString& text) { message->setText(text); }

    void Build() {
        dialog->setObjectName(QStringLiteral("AgentSettingsDialog"));
        dialog->setWindowTitle(QStringLiteral("设置 · AI 与 Agent"));
        dialog->resize(980, 760);
        dialog->setMinimumSize(760, 620);
        auto* outer = new QVBoxLayout(dialog);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(0);
        auto* body = new QHBoxLayout;
        body->setSpacing(0);
        nav = new QListWidget;
        nav->setObjectName(QStringLiteral("agentSettingsNavigation"));
        nav->setIconSize(QSize(15, 15));
        nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        nav->setTextElideMode(Qt::ElideRight);
        const struct { const char* icon; const char* title; } kBuiltInPages[] = {
            {"lucide/sliders-horizontal", "常规"},
            {"lucide/layers", "提供商与模型"},
            {"lucide/shield", "Agent 权限"},
            {"lucide/puzzle", "MCP 连接"},
            {"lucide/folder-open", "导入与导出"},
        };
        for (const auto& entry : kBuiltInPages) {
            nav->addItem(new QListWidgetItem(UiKit::SvgIcon(QString::fromLatin1(entry.icon)), QString::fromUtf8(entry.title)));
        }
        nav->setFixedWidth(182);
        nav->setFrameShape(QFrame::NoFrame);
        nav->setSpacing(3);
        nav->setContentsMargins(8, 14, 8, 0);
        auto* divider = new QFrame;
        divider->setObjectName(QStringLiteral("agentSettingsDivider"));
        divider->setFixedWidth(1);
        // 外侧留白由窗口统一提供，内建页与宿主接入页使用同一内容边界。
        auto* content = new QWidget;
        content->setObjectName(QStringLiteral("applicationSettingsContent"));
        auto* contentLayout = new QVBoxLayout(content);
        contentLayout->setContentsMargins(24, 20, 24, 20);
        contentLayout->setSpacing(0);
        pages = new QStackedWidget(content);
        pages->setObjectName(QStringLiteral("applicationSettingsPages"));
        contentLayout->addWidget(pages);
        body->addWidget(nav);
        body->addWidget(divider);
        body->addWidget(content, 1);
        outer->addLayout(body, 1);
        BuildGeneral();
        BuildProviders();
        BuildPermissions();
        BuildMcp();
        BuildTransfer();
        auto* footer = new QWidget;
        auto* footerLayout = new QHBoxLayout(footer);
        footerLayout->setContentsMargins(20, 12, 20, 12);
        message = Text(QString(), nullptr, true);
        message->setObjectName(QStringLiteral("agentSettingsMessage"));
        footerLayout->addWidget(message, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        auto* saveButton = buttons->button(QDialogButtonBox::Save);
        saveButton->setObjectName(QStringLiteral("agentSaveSettings"));
        saveButton->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/check")));
        saveButton->setText(QStringLiteral("保存设置"));
        buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        footerLayout->addWidget(buttons);
        outer->addWidget(footer);
        QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &AgentSettingsDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &AgentSettingsDialog::reject);
        QObject::connect(nav, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
        nav->setCurrentRow(0);
        LoadProvider(settings.providers.isEmpty() ? -1 : 0);
        UpdateStatus();
    }

    void BuildGeneral() {
        QVBoxLayout* layout = nullptr;
        auto* page = Page(QStringLiteral("AI 工作区"), QStringLiteral("独立助手窗口与外部 MCP 共用地图工具、编辑事务和保存验证。"), layout);
        generalLayout = layout;
        aiEnabled = new QCheckBox(QStringLiteral("启用内置 AI 助手"));
        aiEnabled->setObjectName(QStringLiteral("agentAiEnabled"));
        aiEnabled->setChecked(settings.aiEnabled);
        layout->addWidget(aiEnabled);
        status = Text({}, nullptr, true);
        status->setObjectName(QStringLiteral("agentConfigurationStatus"));
        layout->addWidget(status);
        reducedMotion = new QCheckBox(QStringLiteral("减少界面动画"));
        reducedMotion->setObjectName(QStringLiteral("agentReducedMotion"));
        reducedMotion->setChecked(settings.reducedMotion);
        layout->addSpacing(16);
        layout->addWidget(reducedMotion);
        layout->addSpacing(16);
        layout->addWidget(Text(QStringLiteral("界面字体")));
        uiFont = new QComboBox;
        uiFont->setObjectName(QStringLiteral("settingsUiFont"));
        uiFont->setMaximumWidth(320);
        uiFont->addItem(QStringLiteral("默认（微软雅黑）"), QString());
        for (const QString& family : UiKit::SelectableUiFamilies()) uiFont->addItem(family, family);
        layout->addWidget(uiFont);
        fontPreview = Text(QStringLiteral("触发器 单位 物品 DeathEvent 0123456789"));
        fontPreview->setObjectName(QStringLiteral("settingsUiFontPreview"));
        layout->addWidget(fontPreview);
        QObject::connect(uiFont, &QComboBox::currentIndexChanged, dialog, [this] {
            uiFontFamily = uiFont->currentData().toString();
            QFont preview = QApplication::font();
            if (!uiFontFamily.isEmpty()) preview.setFamilies({uiFontFamily});
            preview.setPixelSize(15);
            fontPreview->setFont(preview);
            if (transferFont) transferFont->setText(uiFontFamily.isEmpty() ? QStringLiteral("默认（微软雅黑）") : uiFontFamily);
        });
        layout->addStretch(1);
        pages->addWidget(page);
        QObject::connect(aiEnabled, &QCheckBox::toggled, dialog, [this](bool value) { settings.aiEnabled = value; UpdateStatus(); });
        QObject::connect(reducedMotion, &QCheckBox::toggled, dialog, [this](bool value) { settings.reducedMotion = value; });
    }

    QVBoxLayout* generalLayout = nullptr;

    void BuildTransfer() {
        QVBoxLayout* layout = nullptr;
        auto* page = Page(QStringLiteral("导入与导出"), QStringLiteral("迁移目录、外观与提供商配置。密钥留在本机。"), layout);
        auto* form = new QFormLayout;
        form->setVerticalSpacing(14);
        transferGame = Edit(QStringLiteral("settingsTransferGameRoot"), QStringLiteral("Warcraft III 安装目录"));
        transferUi = Edit(QStringLiteral("settingsTransferUiRoot"), QStringLiteral("YDWE / KKWE 安装目录"));
        transferFont = Text(QStringLiteral("默认（微软雅黑）"));
        transferFont->setObjectName(QStringLiteral("settingsTransferFont"));
        transferFont->setToolTip(QStringLiteral("可在“常规”页修改字体；未安装的字体名称会保留。"));
        transferTheme = new QComboBox;
        transferTheme->setObjectName(QStringLiteral("settingsTransferTheme"));
        transferTheme->addItem(QStringLiteral("默认主题"), QString());
        for (const auto& id : UiKit::ThemeManager::ThemeIds()) transferTheme->addItem(UiKit::ThemeManager::ThemeLabel(id), id);
        form->addRow(QStringLiteral("游戏目录"), transferGame);
        form->addRow(QStringLiteral("YDWE / KKWE 目录"), transferUi);
        form->addRow(QStringLiteral("界面字体"), transferFont);
        form->addRow(QStringLiteral("主题"), transferTheme);
        layout->addLayout(form);
        transferSummary = Text(QString());
        transferSummary->setObjectName(QStringLiteral("settingsTransferSummary"));
        layout->addWidget(transferSummary);
        auto* actions = new QHBoxLayout;
        importSettings = Button(QStringLiteral("导入设置…"), QStringLiteral("settingsTransferImport"));
        exportSettings = Button(QStringLiteral("导出设置…"), QStringLiteral("settingsTransferExport"));
        importSettings->setEnabled(false); exportSettings->setEnabled(false);
        actions->addWidget(importSettings); actions->addWidget(exportSettings); actions->addStretch(1);
        layout->addLayout(actions);
        layout->addStretch(1);
        pages->addWidget(page);
        QObject::connect(importSettings, &QPushButton::clicked, dialog, [this] {
            const auto path = QFileDialog::getOpenFileName(dialog, QStringLiteral("导入设置"), {}, QStringLiteral("Audastra 设置 (*.json)"));
            if (path.isEmpty()) return;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly) || file.size() > ApplicationSettingsTransfer::MaximumBytes) {
                Message(QStringLiteral("无法读取设置文件，或文件超过2MiB。")); return;
            }
            QString error;
            if (!dialog->ImportSettingsData(file.read(ApplicationSettingsTransfer::MaximumBytes + 1), &error)) Message(error);
        });
        QObject::connect(exportSettings, &QPushButton::clicked, dialog, [this] {
            QString error; const auto bytes = dialog->ExportSettingsData(&error);
            if (bytes.isEmpty()) { Message(error); return; }
            const auto path = QFileDialog::getSaveFileName(dialog, QStringLiteral("导出设置"), QStringLiteral("Audastra-settings.json"),
                QStringLiteral("Audastra 设置 (*.json)"));
            if (path.isEmpty()) return;
            QSaveFile file(path); file.setDirectWriteFallback(false);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
                Message(QStringLiteral("设置文件未写入，原文件保留。")); return;
            }
            Message(QStringLiteral("设置已导出；不含密钥或本机凭据引用。"));
        });
    }

    void RefreshTransferSummary() {
        qsizetype count = 0;
        for (const auto& provider : settings.providers) count += provider.models.size();
        if (transferSummary && applicationLoaded) transferSummary->setText(
            (importedSettings ? QStringLiteral("已暂存导入 · %1 个提供商，%2 个模型") : QStringLiteral("%1 个提供商，%2 个模型"))
                .arg(settings.providers.size()).arg(count));
    }

    void BuildProviders() {
        QVBoxLayout* layout = nullptr;
        auto* page = Page(QStringLiteral("提供商与模型"), QStringLiteral("配置 API 基础地址，获取模型后勾选在助手中使用的模型。"), layout);
        auto* split = new QSplitter(Qt::Horizontal);
        auto* left = new QWidget;
        auto* leftLayout = new QVBoxLayout(left);
        leftLayout->setContentsMargins(0, 0, 12, 0);
        providers = new QListWidget;
        providers->setObjectName(QStringLiteral("agentProviderList"));
        providers->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        providers->setTextElideMode(Qt::ElideRight);
        leftLayout->addWidget(providers, 1);
        auto* providerButtons = new QHBoxLayout;
        auto* addProvider = Button(QStringLiteral("添加"), QStringLiteral("agentAddProvider"));
        auto* deleteProvider = Button(QStringLiteral("移除"), QStringLiteral("agentRemoveProvider"));
        providerButtons->addWidget(addProvider);
        providerButtons->addWidget(deleteProvider);
        leftLayout->addLayout(providerButtons);
        split->addWidget(left);
        auto* scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        providerEditor = new QWidget;
        auto* rightLayout = new QVBoxLayout(providerEditor);
        rightLayout->setContentsMargins(6, 0, 2, 0);
        rightLayout->setSpacing(10);
        auto* form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        providerEnabled = new QCheckBox(QStringLiteral("在助手中可用"));
        providerEnabled->setObjectName(QStringLiteral("agentProviderEnabled"));
        providerName = Edit(QStringLiteral("agentProviderName"), QStringLiteral("提供商名称"));
        protocol = new QComboBox;
        protocol->setObjectName(QStringLiteral("agentProviderProtocol"));
        protocol->addItem(QStringLiteral("OpenAI 兼容 · Chat Completions"), QStringLiteral("openai-chat"));
        protocol->addItem(QStringLiteral("OpenAI 兼容 · Responses"), QStringLiteral("openai-responses"));
        protocol->addItem(QStringLiteral("Anthropic Messages"), QStringLiteral("anthropic"));
        protocol->addItem(QStringLiteral("Google Gemini"), QStringLiteral("gemini"));
        website = Edit(QStringLiteral("agentProviderWebsite"), QStringLiteral("https://example.com"));
        baseUrl = Edit(QStringLiteral("agentProviderBaseUrl"), QStringLiteral("https://api.example.com/v1"));
        form->addRow(QStringLiteral("名称"), providerName);
        form->addRow(QStringLiteral("状态"), providerEnabled);
        form->addRow(QStringLiteral("API 协议"), protocol);
        form->addRow(QStringLiteral("网站"), website);
        form->addRow(QStringLiteral("API 地址"), baseUrl);
        auto* secretRow = new QHBoxLayout;
        secret = Edit(QStringLiteral("agentProviderSecret"), QStringLiteral("未设置，可留空连接本机服务"));
        secret->setMaxLength(32768);
        secret->setEchoMode(QLineEdit::Password);
        auto* reveal = Button(QStringLiteral("显示"));
        reveal->setCheckable(true);
        auto* clear = Button(QStringLiteral("清除"), QStringLiteral("agentClearSecret"));
        secretRow->addWidget(secret, 1);
        secretRow->addWidget(reveal);
        secretRow->addWidget(clear);
        form->addRow(QStringLiteral("API 密钥"), secretRow);
        rightLayout->addLayout(form);
        auto* modelToolbar = new QHBoxLayout;
        fetchModels = Button(QStringLiteral("获取模型"), QStringLiteral("agentFetchModels"));
        cancelFetch = Button(QStringLiteral("取消读取"));
        cancelFetch->setVisible(false);
        auto* addModel = Button(QStringLiteral("手工添加"), QStringLiteral("agentAddModel"));
        auto* deleteModel = Button(QStringLiteral("移除模型"), QStringLiteral("agentRemoveModel"));
        modelToolbar->addWidget(fetchModels);
        modelToolbar->addWidget(cancelFetch);
        modelToolbar->addStretch(1);
        modelToolbar->addWidget(addModel);
        modelToolbar->addWidget(deleteModel);
        rightLayout->addLayout(modelToolbar);
        models = new QTableWidget(0, 4);
        models->setObjectName(QStringLiteral("agentModelTable"));
        models->setHorizontalHeaderLabels({QStringLiteral("启用"), QStringLiteral("模型 ID"), QStringLiteral("上下文"), QStringLiteral("来源")});
        models->setSelectionBehavior(QAbstractItemView::SelectRows);
        models->setSelectionMode(QAbstractItemView::SingleSelection);
        models->setEditTriggers(QAbstractItemView::NoEditTriggers);
        models->verticalHeader()->setVisible(false);
        models->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        models->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        models->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        models->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        models->setShowGrid(false);
        models->setAlternatingRowColors(true);
        models->setMinimumHeight(180);
        rightLayout->addWidget(models, 1);
        modelEditor = new QWidget;
        auto* modelForm = new QFormLayout(modelEditor);
        modelForm->setContentsMargins(0, 0, 0, 0);
        modelId = Edit(QStringLiteral("agentModelId"));
        modelName = Edit(QStringLiteral("agentModelName"));
        context = Tokens(QStringLiteral("agentModelContextOverride"));
        output = Tokens(QStringLiteral("agentModelMaxOutput"));
        contextStatus = Text({}, nullptr, true);
        contextStatus->setObjectName(QStringLiteral("agentModelContextSource"));
        toolsSupported = new QCheckBox(QStringLiteral("允许工具调用"));
        imagesSupported = new QCheckBox(QStringLiteral("允许图片输入"));
        auto* capabilities = new QHBoxLayout;
        capabilities->addWidget(toolsSupported);
        capabilities->addWidget(imagesSupported);
        capabilities->addStretch(1);
        modelForm->addRow(QStringLiteral("模型 ID"), modelId);
        modelForm->addRow(QStringLiteral("显示名称"), modelName);
        modelForm->addRow(QStringLiteral("上下文 tokens"), context);
        modelForm->addRow(QStringLiteral("生效值"), contextStatus);
        modelForm->addRow(QStringLiteral("输出上限"), output);
        modelForm->addRow(QStringLiteral("模型能力"), capabilities);

        auto* thinkingHeaderRow = new QHBoxLayout;
        thinkingSourceStatus = Text(QString(), nullptr, true);
        thinkingSourceStatus->setObjectName(QStringLiteral("agentModelThinkingSource"));
        resetThinkingBtn = Button(QStringLiteral("恢复自动识别"), QStringLiteral("agentResetModelThinking"));
        resetThinkingBtn->setEnabled(false);
        thinkingHeaderRow->addWidget(thinkingSourceStatus, 1);
        thinkingHeaderRow->addWidget(resetThinkingBtn);
        modelForm->addRow(QStringLiteral("思考强度来源"), thinkingHeaderRow);

        auto* thinkingBoxesRow = new QHBoxLayout;
        thinkingBoxesRow->setSpacing(8);
        for (const auto& lv : AllThinkingLevels()) {
            auto* cb = new QCheckBox(ThinkingLevelShortLabel(lv));
            cb->setObjectName(QStringLiteral("agentModelThinking_") + lv);
            cb->setToolTip(ThinkingLevelMenuLabel(lv));
            thinkingLevelChecks.insert(lv, cb);
            thinkingBoxesRow->addWidget(cb);
            QObject::connect(cb, &QCheckBox::toggled, dialog, [this] {
                auto* model = CurrentModel();
                if (loading || model == nullptr) return;
                model->thinkingLevelsCustomized = true;
                QStringList picked;
                for (const auto& candidate : AllThinkingLevels()) {
                    if (thinkingLevelChecks.value(candidate)->isChecked()) picked.push_back(candidate);
                }
                model->customThinkingLevels = picked;
                if (!model->selectedThinkingLevel.isEmpty() && !picked.contains(model->selectedThinkingLevel)) {
                    model->selectedThinkingLevel.clear();
                }
                RefreshModelThinkingUi();
            });
        }
        thinkingBoxesRow->addStretch(1);
        modelForm->addRow(QStringLiteral("支持思考档位"), thinkingBoxesRow);
        QObject::connect(resetThinkingBtn, &QPushButton::clicked, dialog, [this] {
            auto* model = CurrentModel();
            if (loading || model == nullptr) return;
            model->thinkingLevelsCustomized = false;
            model->customThinkingLevels.clear();
            RefreshModelThinkingUi();
        });
        rightLayout->addWidget(modelEditor);
        scroll->setWidget(providerEditor);
        split->addWidget(scroll);
        split->setSizes({196, 530});
        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);
        layout->addWidget(split, 1);
        pages->addWidget(page);
        catalog = new ProviderCatalog(dialog);
        QObject::connect(providers, &QListWidget::currentRowChanged, dialog, [this](int row) { LoadProvider(row); });
        QObject::connect(addProvider, &QPushButton::clicked, dialog, [this] {
            ProviderSettings provider;
            provider.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            provider.name = QStringLiteral("新提供商");
            settings.providers.push_back(provider);
            RefreshProviders(settings.providers.size() - 1);
            providerName->setFocus(); providerName->selectAll();
        });
        QObject::connect(deleteProvider, &QPushButton::clicked, dialog, [this] {
            if (CurrentProvider() == nullptr) return;
            pendingSecrets.remove(CurrentProvider()->id);
            settings.providers.removeAt(providerIndex);
            RefreshProviders(std::min(providerIndex, static_cast<int>(settings.providers.size()) - 1));
        });
        const auto providerEdited = [this] {
            if (loading || CurrentProvider() == nullptr) return;
            catalog->Cancel();
            auto* provider = CurrentProvider();
            if (importedSettings && provider->baseUrl != baseUrl->text().trimmed()) {
                provider->credentialRef.clear();
                secret->setPlaceholderText(QStringLiteral("地址已变化，请重新填写密钥"));
            }
            provider->name = providerName->text(); provider->website = website->text().trimmed();
            provider->baseUrl = baseUrl->text().trimmed(); provider->enabled = providerEnabled->isChecked();
            if (auto* item = providers->item(providerIndex)) item->setText(provider->name.isEmpty() ? QStringLiteral("未命名提供商") : provider->name);
            UpdateStatus();
        };
        for (auto* edit : {providerName, website, baseUrl}) QObject::connect(edit, &QLineEdit::textChanged, dialog, providerEdited);
        QObject::connect(providerEnabled, &QCheckBox::toggled, dialog, providerEdited);
        QObject::connect(protocol, &QComboBox::currentIndexChanged, dialog, [this] {
            if (loading || CurrentProvider() == nullptr) return;
            catalog->Cancel();
            auto* provider = CurrentProvider();
            const auto previous = provider->protocol;
            provider->protocol = protocol->currentData().toString();
            if (importedSettings && previous != provider->protocol) {
                provider->credentialRef.clear();
                secret->setPlaceholderText(QStringLiteral("协议已变化，请重新填写密钥"));
            }
            if (baseUrl->text().isEmpty() || baseUrl->text() == DefaultBase(previous)) baseUrl->setText(DefaultBase(provider->protocol));
        });
        QObject::connect(secret, &QLineEdit::textChanged, dialog, [this] {
            if (!loading && CurrentProvider() != nullptr) {
                if (secret->text().isEmpty()) pendingSecrets.remove(CurrentProvider()->id);
                else pendingSecrets.insert(CurrentProvider()->id, secret->text());
            }
        });
        QObject::connect(reveal, &QPushButton::toggled, dialog, [this](bool checked) { secret->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password); });
        QObject::connect(clear, &QPushButton::clicked, dialog, [this] {
            if (CurrentProvider() == nullptr) return;
            const QSignalBlocker blocker(secret);
            secret->clear(); secret->setPlaceholderText(QStringLiteral("将在保存设置时移除密钥"));
            pendingSecrets.insert(CurrentProvider()->id, QString{});
        });
        QObject::connect(fetchModels, &QPushButton::clicked, dialog, [this] { FetchModels(); });
        QObject::connect(cancelFetch, &QPushButton::clicked, catalog, &ProviderCatalog::Cancel);
        QObject::connect(catalog, &ProviderCatalog::BusyChanged, dialog, [this](bool busy) {
            fetchModels->setEnabled(!busy); cancelFetch->setVisible(busy);
        });
        QObject::connect(catalog, &ProviderCatalog::Failed, dialog, [this](const QString&, const QString& error) { Message(error); });
        QObject::connect(catalog, &ProviderCatalog::ModelsReady, dialog, [this](const QString& id, const QList<ModelSettings>& result) { MergeModels(id, result); });
        QObject::connect(addModel, &QPushButton::clicked, dialog, [this] {
            auto* provider = CurrentProvider(); if (provider == nullptr) return;
            ModelSettings model;
            int suffix = 1;
            do { model.id = QStringLiteral("model-%1").arg(suffix++); }
            while (std::any_of(provider->models.cbegin(), provider->models.cend(), [&model](const auto& existing) { return existing.id == model.id; }));
            model.name = model.id; provider->models.push_back(model);
            RefreshModels(static_cast<int>(provider->models.size()) - 1);
            modelId->setFocus(); modelId->selectAll(); UpdateStatus();
        });
        QObject::connect(deleteModel, &QPushButton::clicked, dialog, [this] {
            if (CurrentModel() == nullptr) return;
            CurrentProvider()->models.removeAt(modelIndex);
            RefreshModels(std::min(modelIndex, static_cast<int>(CurrentProvider()->models.size()) - 1)); UpdateStatus();
        });
        QObject::connect(models, &QTableWidget::currentCellChanged, dialog, [this](int row) { LoadModel(row); });
        QObject::connect(models, &QTableWidget::itemChanged, dialog, [this](QTableWidgetItem* item) {
            if (loading || item->column() != 0 || CurrentProvider() == nullptr) return;
            CurrentProvider()->models[item->row()].enabled = item->checkState() == Qt::Checked; UpdateStatus();
        });
        const auto modelEdited = [this] {
            auto* model = CurrentModel(); if (loading || model == nullptr) return;
            model->id = modelId->text().trimmed(); model->name = modelName->text();
            model->contextOverride = context->text().toLongLong(); model->maxOutputTokens = output->text().toLongLong();
            model->toolsSupported = toolsSupported->isChecked(); model->imagesSupported = imagesSupported->isChecked();
            UpdateModelRow(modelIndex);
            if (!model->thinkingLevelsCustomized) RefreshModelThinkingUi();
            UpdateStatus();
        };
        for (auto* edit : {modelId, modelName, context, output}) QObject::connect(edit, &QLineEdit::textChanged, dialog, modelEdited);
        QObject::connect(toolsSupported, &QCheckBox::toggled, dialog, modelEdited);
        QObject::connect(imagesSupported, &QCheckBox::toggled, dialog, modelEdited);
        RefreshProviders(settings.providers.isEmpty() ? -1 : 0);
    }

    void BuildPermissions() {
        QVBoxLayout* layout = nullptr;
        auto* page = Page(QStringLiteral("Agent 权限"), QStringLiteral("权限在工具执行入口检查；已授权任务范围内连续执行。"), layout);
        for (const auto& entry : {std::pair{QStringLiteral("允许修改地图"), &settings.allowEdits},
            std::pair{QStringLiteral("允许保存地图"), &settings.allowSave}, std::pair{QStringLiteral("允许外部命令"), &settings.allowCommands}}) {
            auto* check = new QCheckBox(entry.first); check->setChecked(*entry.second);
            layout->addWidget(check);
            QObject::connect(check, &QCheckBox::toggled, dialog, [target = entry.second](bool value) { *target = value; });
        }
        layout->addSpacing(12);
        auto* stepForm = new QFormLayout;
        maxAutoStepsSpin = new QSpinBox;
        maxAutoStepsSpin->setObjectName(QStringLiteral("agentMaxAutoSteps"));
        maxAutoStepsSpin->setRange(8, 512);
        maxAutoStepsSpin->setSingleStep(16);
        maxAutoStepsSpin->setMaximumWidth(150);
        maxAutoStepsSpin->setValue(settings.maxAutoSteps);
        maxAutoStepsSpin->setToolTip(QStringLiteral("单次提问自动连续调用模型的最大回合数；达到上限时自动保存进度并等待点击继续。"));
        stepForm->addRow(QStringLiteral("单次自动步数上限"), maxAutoStepsSpin);
        layout->addLayout(stepForm);
        QObject::connect(maxAutoStepsSpin, &QSpinBox::valueChanged, dialog, [this](int val) { settings.maxAutoSteps = val; });
        layout->addStretch(1);
        pages->addWidget(page);
    }

    ExternalMcpServerSettings* CurrentExternalMcp() {
        return externalMcpIndex >= 0 && externalMcpIndex < settings.externalMcpServers.size()
            ? &settings.externalMcpServers[externalMcpIndex] : nullptr;
    }

    void BuildMcp() {
        QVBoxLayout* layout = nullptr;
        auto* page = Page(QStringLiteral("MCP 连接"), QString{}, layout);
        mcpEnabled = new QCheckBox(QStringLiteral("启用本机 HTTP MCP（供外部客户端连入编辑器）"));
        mcpEnabled->setObjectName(QStringLiteral("agentMcpEnabled"));
        mcpEnabled->setChecked(settings.mcpEnabled);
        layout->addWidget(mcpEnabled);
        auto* form = new QFormLayout;
        port = new QSpinBox;
        port->setObjectName(QStringLiteral("agentMcpPort"));
        port->setRange(1, 65535); port->setValue(settings.mcpPort);
        port->setMaximumWidth(150);
        endpoint = Text({}); endpoint->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addRow(QStringLiteral("端口"), port);
        form->addRow(QStringLiteral("监听地址"), endpoint);
        layout->addLayout(form);
        auto* connectionButtons = new QHBoxLayout;
        auto* copyAddress = Button(QStringLiteral("复制地址"));
        copyConfig = Button(QStringLiteral("复制客户端配置"), QStringLiteral("agentCopyMcpConfig"));
        copyConfig->setEnabled(false);
        connectionButtons->addWidget(copyAddress); connectionButtons->addWidget(copyConfig); connectionButtons->addStretch(1);
        layout->addLayout(connectionButtons);
        mcpStatus = Text(QString(), nullptr, true);
        layout->addWidget(mcpStatus);

        auto* extDivider = new QFrame;
        extDivider->setObjectName(QStringLiteral("agentSettingsDivider"));
        extDivider->setFixedHeight(1);
        layout->addWidget(extDivider);

        layout->addWidget(Text(QStringLiteral("外部 MCP 服务器")));
        auto* extToolbar = new QHBoxLayout;
        auto* addExtBtn = Button(QStringLiteral("添加服务器"), QStringLiteral("agentAddExternalMcp"));
        auto* importExtJsonBtn = Button(QStringLiteral("粘贴导入 JSON…"), QStringLiteral("agentImportExternalMcpJson"));
        auto* removeExtBtn = Button(QStringLiteral("移除"), QStringLiteral("agentRemoveExternalMcp"));
        extToolbar->addWidget(addExtBtn);
        extToolbar->addWidget(importExtJsonBtn);
        extToolbar->addWidget(removeExtBtn);
        extToolbar->addStretch(1);
        layout->addLayout(extToolbar);

        auto* extSplit = new QSplitter(Qt::Horizontal);
        extMcpList = new QListWidget;
        extMcpList->setObjectName(QStringLiteral("agentExternalMcpList"));
        extMcpList->setMinimumHeight(130);
        extMcpList->setMaximumHeight(200);
        extSplit->addWidget(extMcpList);

        extMcpEditor = new QWidget;
        auto* extForm = new QFormLayout(extMcpEditor);
        extForm->setContentsMargins(8, 0, 0, 0);
        extForm->setVerticalSpacing(6);
        extMcpEnabled = new QCheckBox(QStringLiteral("启用此 MCP 服务器"));
        extMcpEnabled->setObjectName(QStringLiteral("agentExternalMcpEnabled"));
        extMcpName = Edit(QStringLiteral("agentExternalMcpName"));
        extMcpTransport = new QComboBox;
        extMcpTransport->setObjectName(QStringLiteral("agentExternalMcpTransport"));
        extMcpTransport->addItem(QStringLiteral("本地进程 (stdio)"), QStringLiteral("stdio"));
        extMcpTransport->addItem(QStringLiteral("Streamable HTTP"), QStringLiteral("http"));
        extMcpPerm = new QComboBox;
        extMcpPerm->setObjectName(QStringLiteral("agentExternalMcpPermission"));
        extMcpPerm->addItem(QStringLiteral("需完全访问（默认）"), QStringLiteral("full"));
        extMcpPerm->addItem(QStringLiteral("需编辑并保存"), QStringLiteral("save"));
        extMcpPerm->addItem(QStringLiteral("需可编辑"), QStringLiteral("edit"));
        extMcpPerm->addItem(QStringLiteral("只读可用"), QStringLiteral("read"));
        extMcpCommand = Edit(QStringLiteral("agentExternalMcpCommand"), QStringLiteral("npx / uvx / node / 可执行文件路径"));
        extMcpArgs = Edit(QStringLiteral("agentExternalMcpArgs"), QStringLiteral("参数"));
        extMcpCwd = Edit(QStringLiteral("agentExternalMcpCwd"), QStringLiteral("工作目录（可选）"));
        extMcpUrl = Edit(QStringLiteral("agentExternalMcpUrl"), QStringLiteral("https://…/mcp"));
        auto* extSecretRow = new QHBoxLayout;
        extMcpSecret = Edit(QStringLiteral("agentExternalMcpSecret"), QStringLiteral("未设置"));
        extMcpSecret->setEchoMode(QLineEdit::Password);
        auto* clearExtSecret = Button(QStringLiteral("清除"), QStringLiteral("agentClearExternalMcpSecret"));
        extSecretRow->addWidget(extMcpSecret, 1);
        extSecretRow->addWidget(clearExtSecret);
        extMcpSecretEnv = Edit(QStringLiteral("agentExternalMcpSecretEnv"), QString::fromLatin1(kDefaultExternalMcpCredentialEnv));
        extMcpSecretEnv->setMaxLength(128);
        extMcpAuthMode = new QComboBox;
        extMcpAuthMode->setObjectName(QStringLiteral("agentExternalMcpAuthMode"));
        extMcpAuthMode->addItem(QStringLiteral("Bearer 令牌"), false);
        extMcpAuthMode->addItem(QStringLiteral("完整 Authorization 值"), true);
        extMcpExtras = new QTableWidget(0, 2);
        extMcpExtras->setObjectName(QStringLiteral("agentExternalMcpExtraSecrets"));
        extMcpExtras->verticalHeader()->hide();
        extMcpExtras->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
        extMcpExtras->horizontalHeader()->setStretchLastSection(true);
        extMcpExtras->setColumnWidth(0, 180);
        extMcpExtras->setSelectionBehavior(QAbstractItemView::SelectRows);
        extMcpExtras->setSelectionMode(QAbstractItemView::SingleSelection);
        extMcpExtras->setMinimumHeight(96);
        extMcpExtras->setMaximumHeight(150);
        extMcpExtras->setItemDelegateForColumn(1, new SecretValueDelegate(extMcpExtras, [this](int row, const QString& value) {
            auto* cur = CurrentExternalMcp();
            if (cur == nullptr || row < 0 || row >= cur->extraSecrets.size()) return;
            pendingMcpSecrets.insert(cur->extraSecrets[row].id, value);
            extMcpExtras->item(row, 1)->setText(QStringLiteral("已填写"));
        }));
        auto* addExtra = Button(QStringLiteral("添加"), QStringLiteral("agentAddExternalMcpExtraSecret"));
        auto* removeExtra = Button(QStringLiteral("移除"), QStringLiteral("agentRemoveExternalMcpExtraSecret"));
        auto* extrasRow = new QHBoxLayout;
        auto* extrasButtons = new QVBoxLayout;
        extrasButtons->addWidget(addExtra); extrasButtons->addWidget(removeExtra); extrasButtons->addStretch(1);
        extrasRow->addWidget(extMcpExtras, 1); extrasRow->addLayout(extrasButtons);

        extForm->addRow(QStringLiteral("状态"), extMcpEnabled);
        extForm->addRow(QStringLiteral("名称"), extMcpName);
        extForm->addRow(QStringLiteral("传输方式"), extMcpTransport);
        extForm->addRow(QStringLiteral("最低权限"), extMcpPerm);
        extForm->addRow(QStringLiteral("启动命令"), extMcpCommand);
        extForm->addRow(QStringLiteral("命令参数"), extMcpArgs);
        extForm->addRow(QStringLiteral("工作目录"), extMcpCwd);
        extForm->addRow(QStringLiteral("HTTP 地址"), extMcpUrl);
        extForm->addRow(QStringLiteral("鉴权密钥"), extSecretRow);
        extForm->addRow(QStringLiteral("密钥变量名"), extMcpSecretEnv);
        extForm->addRow(QStringLiteral("鉴权方式"), extMcpAuthMode);
        extMcpExtrasLabel = new QLabel;
        extForm->addRow(extMcpExtrasLabel, extrasRow);
        extSplit->addWidget(extMcpEditor);
        extSplit->setSizes({180, 480});
        layout->addWidget(extSplit);

        layout->addSpacing(8);
        layout->addWidget(Text(QStringLiteral("工具启用列表（含内置工具与已发现的外部 MCP 工具）"), nullptr, true));
        auto* search = Edit(QStringLiteral("agentToolSearch"), QStringLiteral("筛选工具名称…"));
        search->setClearButtonEnabled(true);
        UiKit::InstallSearchIcon(search);
        layout->addWidget(search);
        toolList = new QListWidget; toolList->setObjectName(QStringLiteral("agentMcpTools"));
        toolList->setAlternatingRowColors(true);
        toolList->setMinimumHeight(140);
        layout->addWidget(toolList, 1);

        auto* mcpScroll = new QScrollArea;
        mcpScroll->setObjectName(QStringLiteral("agentMcpSettingsScroll"));
        mcpScroll->setFrameShape(QFrame::NoFrame);
        mcpScroll->setWidgetResizable(true);
        mcpScroll->setWidget(page);
        pages->addWidget(mcpScroll);

        QObject::connect(mcpEnabled, &QCheckBox::toggled, dialog, [this](bool value) { settings.mcpEnabled = value; });
        QObject::connect(port, &QSpinBox::valueChanged, dialog, [this](int value) { settings.mcpPort = static_cast<quint16>(value); UpdateEndpoint(); });
        QObject::connect(copyAddress, &QPushButton::clicked, dialog, [this] { QApplication::clipboard()->setText(endpoint->text()); });
        QObject::connect(copyConfig, &QPushButton::clicked, dialog, [this] {
            if (mcpToken.isEmpty()) return;
            const QJsonObject connection{{QStringLiteral("url"), endpoint->text()},
                {QStringLiteral("headers"), QJsonObject{{QStringLiteral("Authorization"), QStringLiteral("Bearer ") + mcpToken}}}};
            const QJsonObject config{{QStringLiteral("mcpServers"), QJsonObject{{QStringLiteral("forge"), connection}}}};
            QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Indented)));
            Message(QStringLiteral("已复制含本机访问令牌的客户端配置，请只交给本机可信客户端。"));
        });
        QObject::connect(extMcpList, &QListWidget::currentRowChanged, dialog, [this](int row) { LoadExternalMcp(row); });
        QObject::connect(addExtBtn, &QPushButton::clicked, dialog, [this] {
            ExternalMcpServerSettings srv;
            srv.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            srv.name = QStringLiteral("新 MCP 服务器");
            srv.transport = QStringLiteral("stdio");
            srv.minimumPermission = QStringLiteral("full");
            settings.externalMcpServers.push_back(srv);
            RefreshExternalMcps(static_cast<int>(settings.externalMcpServers.size()) - 1);
            extMcpName->setFocus(); extMcpName->selectAll();
        });
        QObject::connect(removeExtBtn, &QPushButton::clicked, dialog, [this] {
            if (auto* cur = CurrentExternalMcp(); cur != nullptr) {
                pendingMcpSecrets.remove(cur->id);
                for (const auto& extra : cur->extraSecrets) pendingMcpSecrets.remove(extra.id);
                settings.externalMcpServers.removeAt(externalMcpIndex);
            } else if (const auto rejected = externalMcpIndex - settings.externalMcpServers.size();
                rejected >= 0 && rejected < settings.rejectedExternalMcpServers.size()) {
                settings.rejectedExternalMcpServers.removeAt(rejected);
                Message({});
            } else return;
            const auto count = settings.externalMcpServers.size() + settings.rejectedExternalMcpServers.size();
            RefreshExternalMcps(std::min(externalMcpIndex, static_cast<int>(count) - 1));
        });
        QObject::connect(addExtra, &QPushButton::clicked, dialog, [this] {
            auto* cur = CurrentExternalMcp();
            if (cur == nullptr || cur->extraSecrets.size() >= kMaximumExternalMcpSecrets) return;
            cur->extraSecrets.push_back({QUuid::createUuid().toString(QUuid::WithoutBraces), {}, {}});
            const auto row = static_cast<int>(cur->extraSecrets.size()) - 1;
            RefreshExtraSecrets(row);
            extMcpExtras->editItem(extMcpExtras->item(row, 0));
        });
        QObject::connect(removeExtra, &QPushButton::clicked, dialog, [this] {
            auto* cur = CurrentExternalMcp();
            const auto row = extMcpExtras->currentRow();
            if (cur == nullptr || row < 0 || row >= cur->extraSecrets.size()) return;
            pendingMcpSecrets.remove(cur->extraSecrets[row].id);
            cur->extraSecrets.removeAt(row);
            RefreshExtraSecrets(std::min(row, static_cast<int>(cur->extraSecrets.size()) - 1));
        });
        QObject::connect(extMcpExtras, &QTableWidget::itemChanged, dialog, [this](QTableWidgetItem* item) {
            auto* cur = CurrentExternalMcp();
            if (loading || cur == nullptr || item->column() != 0 || item->row() >= cur->extraSecrets.size()) return;
            cur->extraSecrets[item->row()].name = item->text().trimmed();
        });
        QObject::connect(importExtJsonBtn, &QPushButton::clicked, dialog, [this] { PromptImportExternalMcpJson(); });
        const auto extEdited = [this] {
            auto* cur = CurrentExternalMcp();
            if (loading || cur == nullptr) return;
            cur->enabled = extMcpEnabled->isChecked();
            cur->name = extMcpName->text().trimmed();
            cur->transport = extMcpTransport->currentData().toString();
            cur->minimumPermission = extMcpPerm->currentData().toString();
            cur->command = extMcpCommand->text().trimmed();
            cur->cwd = extMcpCwd->text().trimmed();
            cur->url = extMcpUrl->text().trimmed();
            cur->credentialEnv = extMcpSecretEnv->text().trimmed();
            cur->authorizationRaw = extMcpAuthMode->currentData().toBool();
            UpdateExternalMcpTransportVisibility();
            if (auto* item = extMcpList->item(externalMcpIndex)) {
                item->setText(cur->name.isEmpty() ? QStringLiteral("未命名 MCP") : cur->name);
            }
        };
        QObject::connect(extMcpEnabled, &QCheckBox::toggled, dialog, extEdited);
        for (auto* e : {extMcpName, extMcpCommand, extMcpCwd, extMcpUrl, extMcpSecretEnv}) {
            QObject::connect(e, &QLineEdit::textChanged, dialog, extEdited);
        }
        // 参数只在参数栏本身被编辑时重新解析，改其他字段不会把已保存的参数重新拆分。
        QObject::connect(extMcpArgs, &QLineEdit::textChanged, dialog, [this](const QString& text) {
            auto* cur = CurrentExternalMcp();
            if (loading || cur == nullptr) return;
            cur->args = SplitCommandArgs(text);
        });
        QObject::connect(extMcpTransport, &QComboBox::currentIndexChanged, dialog, extEdited);
        QObject::connect(extMcpPerm, &QComboBox::currentIndexChanged, dialog, extEdited);
        QObject::connect(extMcpAuthMode, &QComboBox::currentIndexChanged, dialog, extEdited);
        QObject::connect(extMcpSecret, &QLineEdit::textChanged, dialog, [this] {
            if (loading || CurrentExternalMcp() == nullptr) return;
            if (extMcpSecret->text().isEmpty()) pendingMcpSecrets.remove(CurrentExternalMcp()->id);
            else pendingMcpSecrets.insert(CurrentExternalMcp()->id, extMcpSecret->text());
        });
        QObject::connect(clearExtSecret, &QPushButton::clicked, dialog, [this] {
            if (CurrentExternalMcp() == nullptr) return;
            const QSignalBlocker blocker(extMcpSecret);
            extMcpSecret->clear();
            extMcpSecret->setPlaceholderText(QStringLiteral("将在保存设置时移除密钥"));
            pendingMcpSecrets.insert(CurrentExternalMcp()->id, QString{});
        });
        QObject::connect(toolList, &QListWidget::itemChanged, dialog, [this](QListWidgetItem* item) {
            const auto name = item->data(Qt::UserRole).toString();
            settings.disabledTools.removeAll(name);
            if (item->checkState() != Qt::Checked) settings.disabledTools.push_back(name);
        });
        QObject::connect(search, &QLineEdit::textChanged, dialog, [this](const QString& value) {
            for (int row = 0; row < toolList->count(); ++row) toolList->item(row)->setHidden(!toolList->item(row)->text().contains(value, Qt::CaseInsensitive));
        });
        UpdateEndpoint();
        RefreshExternalMcps(settings.externalMcpServers.isEmpty() ? -1 : 0);
    }

    // 参数栏的引号规则与 QProcess::splitCommand 一致：空白分隔，双引号包裹含空白的参数，
    // 引号内连续三个双引号表示一个字面双引号；另外保留 "" 表示的空参数，保证与 JoinCommandArgs 往返无损。
    static QString JoinCommandArgs(const QStringList& args) {
        QStringList formatted;
        for (const QString& arg : args) {
            bool needsQuotes = arg.isEmpty() || arg.contains(QLatin1Char('"'));
            for (const QChar ch : arg) needsQuotes = needsQuotes || ch.isSpace();
            if (!needsQuotes) {
                formatted.push_back(arg);
                continue;
            }
            QString escaped = arg;
            escaped.replace(QLatin1Char('"'), QStringLiteral("\"\"\""));
            formatted.push_back(QLatin1Char('"') + escaped + QLatin1Char('"'));
        }
        return formatted.join(QLatin1Char(' '));
    }

    static QStringList SplitCommandArgs(const QString& text) {
        QStringList args;
        QString token;
        bool tokenStarted = false;
        bool inQuote = false;
        int quoteCount = 0;
        for (const QChar ch : text) {
            if (ch == QLatin1Char('"')) {
                tokenStarted = true;
                if (++quoteCount == 3) {
                    quoteCount = 0;
                    token.append(ch);
                }
                continue;
            }
            if (quoteCount == 1) inQuote = !inQuote;
            quoteCount = 0;
            if (!inQuote && ch.isSpace()) {
                if (tokenStarted) args.push_back(token);
                token.clear();
                tokenStarted = false;
            } else {
                token.append(ch);
                tokenStarted = true;
            }
        }
        if (tokenStarted) args.push_back(token);
        return args;
    }

    void UpdateExternalMcpTransportVisibility() {
        const bool isHttp = extMcpTransport && extMcpTransport->currentData().toString() == QStringLiteral("http");
        if (extMcpCommand) extMcpCommand->setEnabled(!isHttp);
        if (extMcpArgs) extMcpArgs->setEnabled(!isHttp);
        if (extMcpCwd) extMcpCwd->setEnabled(!isHttp);
        if (extMcpSecretEnv) extMcpSecretEnv->setEnabled(!isHttp);
        if (extMcpUrl) extMcpUrl->setEnabled(isHttp);
        if (extMcpAuthMode) extMcpAuthMode->setEnabled(isHttp);
        if (extMcpExtras) {
            extMcpExtrasLabel->setText(isHttp ? QStringLiteral("其他请求头") : QStringLiteral("其他密钥"));
            extMcpExtras->setHorizontalHeaderLabels({isHttp ? QStringLiteral("请求头") : QStringLiteral("变量名"), QStringLiteral("取值")});
        }
    }

    void RefreshExtraSecrets(int selected) {
        const auto* cur = CurrentExternalMcp();
        const QSignalBlocker blocker(extMcpExtras);
        extMcpExtras->setRowCount(cur != nullptr ? static_cast<int>(cur->extraSecrets.size()) : 0);
        for (int row = 0; row < extMcpExtras->rowCount(); ++row) {
            const auto& extra = cur->extraSecrets[row];
            extMcpExtras->setItem(row, 0, new QTableWidgetItem(extra.name));
            extMcpExtras->setItem(row, 1, new QTableWidgetItem(pendingMcpSecrets.contains(extra.id) ? QStringLiteral("已填写")
                : extra.credentialRef.isEmpty() ? QStringLiteral("未设置") : QStringLiteral("已保存")));
        }
        if (selected >= 0) extMcpExtras->setCurrentCell(selected, 0);
    }

    void RefreshExternalMcps(int selected) {
        {
            const QSignalBlocker blocker(extMcpList);
            extMcpList->clear();
            for (const auto& s : settings.externalMcpServers) {
                extMcpList->addItem(s.name.isEmpty() ? QStringLiteral("未命名 MCP") : s.name);
            }
            for (const auto& rejected : settings.rejectedExternalMcpServers) {
                auto* item = new QListWidgetItem(QStringLiteral("%1（有误）").arg(rejected.name), extMcpList);
                item->setToolTip(rejected.reason);
            }
            extMcpList->setCurrentRow(selected);
        }
        LoadExternalMcp(selected);
    }

    void LoadExternalMcp(int row) {
        loading = true;
        externalMcpIndex = row;
        auto* cur = CurrentExternalMcp();
        if (const auto rejected = row - settings.externalMcpServers.size(); rejected >= 0 && rejected < settings.rejectedExternalMcpServers.size())
            Message(QStringLiteral("%1：%2").arg(settings.rejectedExternalMcpServers[rejected].name, settings.rejectedExternalMcpServers[rejected].reason));
        extMcpEditor->setEnabled(cur != nullptr);
        extMcpEnabled->setChecked(cur != nullptr && cur->enabled);
        extMcpName->setText(cur != nullptr ? cur->name : QString{});
        extMcpTransport->setCurrentIndex(cur != nullptr ? std::max(0, extMcpTransport->findData(cur->transport)) : 0);
        extMcpPerm->setCurrentIndex(cur != nullptr ? std::max(0, extMcpPerm->findData(cur->minimumPermission)) : 0);
        extMcpCommand->setText(cur != nullptr ? cur->command : QString{});
        extMcpArgs->setText(cur != nullptr ? JoinCommandArgs(cur->args) : QString{});
        extMcpCwd->setText(cur != nullptr ? cur->cwd : QString{});
        extMcpUrl->setText(cur != nullptr ? cur->url : QString{});
        extMcpSecret->setText(cur != nullptr ? pendingMcpSecrets.value(cur->id) : QString{});
        extMcpSecret->setPlaceholderText(cur != nullptr && !cur->credentialRef.isEmpty()
            ? QStringLiteral("已保存，留空保持不变")
            : QStringLiteral("未设置"));
        extMcpSecretEnv->setText(cur != nullptr ? cur->credentialEnv : QString{});
        extMcpAuthMode->setCurrentIndex(cur != nullptr && cur->authorizationRaw ? 1 : 0);
        RefreshExtraSecrets(-1);
        UpdateExternalMcpTransportVisibility();
        loading = false;
    }

    void PromptImportExternalMcpJson() {
        QDialog importDlg(dialog);
        importDlg.setWindowTitle(QStringLiteral("粘贴导入 MCP 配置 (mcpServers JSON)"));
        importDlg.resize(540, 360);
        auto* v = new QVBoxLayout(&importDlg);
        v->addWidget(Text(QStringLiteral("粘贴 mcpServers JSON"), &importDlg, true));
        auto* editor = new QPlainTextEdit(&importDlg);
        editor->setObjectName(QStringLiteral("agentImportExternalMcpJsonText"));
        editor->setPlaceholderText(QStringLiteral("{\n  \"mcpServers\": {\n    \"war3-autotest\": {\n      \"command\": \"node\",\n      \"args\": [\"server.js\"]\n    }\n  }\n}"));
        v->addWidget(editor, 1);
        auto* errLabel = Text(QString(), &importDlg, true);
        v->addWidget(errLabel);
        auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &importDlg);
        btns->button(QDialogButtonBox::Ok)->setText(QStringLiteral("解析并添加"));
        btns->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        v->addWidget(btns);
        QObject::connect(btns, &QDialogButtonBox::rejected, &importDlg, &QDialog::reject);
        QObject::connect(btns, &QDialogButtonBox::accepted, &importDlg, [&] {
            QHash<QString, QString> secrets;
            QString err;
            auto parsed = ExternalMcpManager::ParseMcpServersJson(editor->toPlainText(), &secrets, &err);
            if (parsed.isEmpty()) {
                errLabel->setText(err);
                return;
            }
            for (auto& item : parsed) settings.externalMcpServers.push_back(item);
            for (auto it = secrets.constBegin(); it != secrets.constEnd(); ++it) {
                pendingMcpSecrets.insert(it.key(), it.value());
            }
            RefreshExternalMcps(static_cast<int>(settings.externalMcpServers.size()) - 1);
            const QString added = QStringLiteral("已添加 %1 个外部 MCP 服务器（停用）。").arg(parsed.size());
            Message(err.isEmpty() ? added : added + err);
            importDlg.accept();
        });
        importDlg.exec();
    }

    void UpdateStatus() {
        RefreshTransferSummary();
        qsizetype count = 0;
        for (const auto& provider : settings.providers) if (provider.enabled && !provider.baseUrl.isEmpty())
            for (const auto& model : provider.models) if (model.enabled && !model.id.isEmpty()) ++count;
        status->setText(!settings.aiEnabled ? QStringLiteral("内置 AI 已关闭；MCP 可单独开启。")
            : count == 0 ? QStringLiteral("已开启，尚无可选模型。请添加提供商，并获取或手工添加模型。")
            : QStringLiteral("已配置 %1 个可选模型。助手运行时会检查连接、密钥与模型能力。").arg(count));
    }

    void UpdateEndpoint() { endpoint->setText(QStringLiteral("http://127.0.0.1:%1/mcp").arg(settings.mcpPort)); }

    void RefreshProviders(qsizetype selected) {
        { const QSignalBlocker blocker(providers); providers->clear();
            for (const auto& provider : settings.providers) providers->addItem(provider.name.isEmpty() ? QStringLiteral("未命名提供商") : provider.name);
            providers->setCurrentRow(static_cast<int>(selected)); }
        LoadProvider(static_cast<int>(selected));
    }

    void LoadProvider(int row) {
        if (catalog != nullptr) catalog->Cancel();
        loading = true; providerIndex = row; modelIndex = -1;
        auto* provider = CurrentProvider(); providerEditor->setEnabled(provider != nullptr);
        providerName->setText(provider != nullptr ? provider->name : QString{});
        website->setText(provider != nullptr ? provider->website : QString{});
        baseUrl->setText(provider != nullptr ? provider->baseUrl : QString{});
        providerEnabled->setChecked(provider != nullptr && provider->enabled);
        protocol->setCurrentIndex(provider != nullptr ? protocol->findData(provider->protocol) : 0);
        secret->setText(provider != nullptr ? pendingSecrets.value(provider->id) : QString{});
        secret->setEchoMode(QLineEdit::Password);
        secret->setPlaceholderText(provider != nullptr && !provider->credentialRef.isEmpty()
            ? QStringLiteral("已保存，留空保持原密钥") : QStringLiteral("未设置，可留空连接本机服务"));
        loading = false;
        RefreshModels(provider == nullptr || provider->models.isEmpty() ? -1 : 0);
    }

    void RefreshModels(int selected) {
        loading = true;
        const auto* provider = CurrentProvider(); models->clearContents();
        models->setRowCount(provider != nullptr ? static_cast<int>(provider->models.size()) : 0);
        if (provider != nullptr) for (int row = 0; row < models->rowCount(); ++row) UpdateModelRow(row);
        loading = false;
        models->setCurrentCell(selected, selected >= 0 ? 1 : -1);
        LoadModel(selected);
    }

    void UpdateModelRow(int row) {
        const QSignalBlocker blocker(models);
        const auto& model = CurrentProvider()->models[row];
        if (models->item(row, 0) == nullptr) {
            for (int column = 0; column < 4; ++column) models->setItem(row, column, new QTableWidgetItem);
            models->item(row, 0)->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable);
        }
        const auto effective = ResolveContextWindow(model);
        models->item(row, 0)->setCheckState(model.enabled ? Qt::Checked : Qt::Unchecked);
        models->item(row, 1)->setText(model.id);
        models->item(row, 1)->setToolTip(model.name);
        models->item(row, 2)->setText(QString::number(effective.tokens));
        models->item(row, 3)->setText(effective.source);
        if (row == modelIndex) contextStatus->setText(QStringLiteral("%1 tokens · %2%3")
            .arg(effective.tokens).arg(effective.source, effective.estimated ? QStringLiteral("（估算）") : QString{}));
    }

    void RefreshModelThinkingUi() {
        const bool wasLoading = loading;
        loading = true;
        const auto* provider = CurrentProvider();
        const auto* model = CurrentModel();
        if (provider == nullptr || model == nullptr) {
            for (auto* cb : thinkingLevelChecks) cb->setChecked(false);
            if (thinkingSourceStatus) thinkingSourceStatus->clear();
            if (resetThinkingBtn) resetThinkingBtn->setEnabled(false);
            loading = wasLoading;
            return;
        }
        const auto cap = ResolveThinkingCapability(*model, provider->protocol, provider->baseUrl);
        for (auto it = thinkingLevelChecks.cbegin(); it != thinkingLevelChecks.cend(); ++it) {
            it.value()->setChecked(cap.levels.contains(it.key()));
        }
        if (thinkingSourceStatus) {
            if (!cap.discovered) {
                thinkingSourceStatus->setText(QStringLiteral("未识别"));
            } else if (cap.levels.isEmpty()) {
                thinkingSourceStatus->setText(QStringLiteral("%1 · 无思考档位").arg(cap.source));
            } else {
                thinkingSourceStatus->setText(QStringLiteral("%1 · %2").arg(cap.source, cap.levels.join(QStringLiteral(", "))));
            }
        }
        if (resetThinkingBtn) resetThinkingBtn->setEnabled(model->thinkingLevelsCustomized);
        loading = wasLoading;
    }

    void LoadModel(int row) {
        loading = true; modelIndex = row;
        const auto* model = CurrentModel(); modelEditor->setEnabled(model != nullptr);
        modelId->setText(model != nullptr ? model->id : QString{});
        modelName->setText(model != nullptr ? model->name : QString{});
        context->setText(model != nullptr && model->contextOverride > 0 ? QString::number(model->contextOverride) : QString{});
        output->setText(model != nullptr && model->maxOutputTokens > 0 ? QString::number(model->maxOutputTokens) : QString{});
        toolsSupported->setChecked(model != nullptr && model->toolsSupported);
        imagesSupported->setChecked(model != nullptr && model->imagesSupported);
        if (model != nullptr) UpdateModelRow(row); else contextStatus->clear();
        RefreshModelThinkingUi();
        loading = false;
    }

    void FetchModels() {
        const auto* provider = CurrentProvider(); if (provider == nullptr) return;
        QString error;
        const QString value = pendingSecrets.contains(provider->id) ? pendingSecrets.value(provider->id) : credentialStore->Read(provider->credentialRef, &error);
        if (!error.isEmpty()) { Message(error); return; }
        Message(QStringLiteral("正在读取站点实际模型目录…"));
        catalog->Fetch(*provider, value);
    }

    void MergeModels(const QString& id, const QList<ModelSettings>& result) {
        auto* provider = CurrentProvider(); if (provider == nullptr || provider->id != id) return;
        for (const auto& fetched : result) {
            auto existing = std::find_if(provider->models.begin(), provider->models.end(), [&fetched](const auto& model) { return model.id == fetched.id; });
            if (existing == provider->models.end()) provider->models.push_back(fetched);
            else {
                existing->providerContext = fetched.providerContext;
                if (!fetched.providerThinkingLevels.isEmpty()) existing->providerThinkingLevels = fetched.providerThinkingLevels;
                if (existing->maxOutputTokens == 0) existing->maxOutputTokens = fetched.maxOutputTokens;
                if (existing->name.isEmpty() || existing->name == existing->id) existing->name = fetched.name;
            }
        }
        RefreshModels(provider->models.isEmpty() ? -1 : std::max(modelIndex, 0));
        Message(QStringLiteral("已读取 %1 个模型；新模型需勾选启用，原有配置保留。").arg(result.size())); UpdateStatus();
    }

    void ClearSecrets() {
        for (auto iterator = pendingSecrets.begin(); iterator != pendingSecrets.end(); ++iterator) iterator.value().fill(QChar(0));
        pendingSecrets.clear();
        for (auto iterator = pendingMcpSecrets.begin(); iterator != pendingMcpSecrets.end(); ++iterator) iterator.value().fill(QChar(0));
        pendingMcpSecrets.clear();
        const QSignalBlocker blocker(secret); secret->clear();
        if (extMcpSecret) { const QSignalBlocker b2(extMcpSecret); extMcpSecret->clear(); }
    }

    AgentSettingsDialog* dialog;
    AgentSettings settings;
    AgentSettings original;
    std::unique_ptr<CredentialStore> credentials;
    CredentialStore* credentialStore;
    std::function<bool(const AgentSettings&, QString*)> commit;
    QHash<QString, QString> pendingSecrets;
    QHash<QString, QString> pendingMcpSecrets;
    QString mcpToken;
    bool loading = false;
    int providerIndex = -1;
    int modelIndex = -1;
    int externalMcpIndex = -1;
    QListWidget *nav = nullptr, *providers = nullptr, *toolList = nullptr, *extMcpList = nullptr;
    QStackedWidget* pages = nullptr;
    QWidget *providerEditor = nullptr, *modelEditor = nullptr, *extMcpEditor = nullptr;
    QCheckBox *aiEnabled = nullptr, *reducedMotion = nullptr, *providerEnabled = nullptr,
        *toolsSupported = nullptr, *imagesSupported = nullptr, *mcpEnabled = nullptr, *extMcpEnabled = nullptr;
    QLineEdit *providerName = nullptr, *website = nullptr, *baseUrl = nullptr, *secret = nullptr,
        *modelId = nullptr, *modelName = nullptr, *context = nullptr, *output = nullptr,
        *extMcpName = nullptr, *extMcpCommand = nullptr, *extMcpArgs = nullptr, *extMcpCwd = nullptr,
        *extMcpUrl = nullptr, *extMcpSecret = nullptr, *extMcpSecretEnv = nullptr;
    QComboBox *protocol = nullptr, *extMcpTransport = nullptr, *extMcpPerm = nullptr, *extMcpAuthMode = nullptr;
    QComboBox* uiFont = nullptr;
    QLabel* fontPreview = nullptr;
    QString uiFontFamily;
    bool applicationLoaded = false, importedSettings = false;
    QLineEdit *transferGame = nullptr, *transferUi = nullptr;
    QComboBox* transferTheme = nullptr;
    QLabel *transferFont = nullptr, *transferSummary = nullptr;
    QPushButton *importSettings = nullptr, *exportSettings = nullptr;
    QTableWidget *models = nullptr, *extMcpExtras = nullptr;
    QLabel* extMcpExtrasLabel = nullptr;
    QSpinBox *port = nullptr, *maxAutoStepsSpin = nullptr;
    QLabel *status = nullptr, *contextStatus = nullptr, *thinkingSourceStatus = nullptr, *message = nullptr, *endpoint = nullptr, *mcpStatus = nullptr;
    QPushButton *fetchModels = nullptr, *cancelFetch = nullptr, *copyConfig = nullptr, *resetThinkingBtn = nullptr;
    QHash<QString, QCheckBox*> thinkingLevelChecks;
    ProviderCatalog* catalog = nullptr;
};

AgentSettingsDialog::AgentSettingsDialog(const AgentSettings& settings, QWidget* parent)
    : QDialog(parent), impl_(std::make_unique<Impl>(this, settings)) {}

AgentSettingsDialog::~AgentSettingsDialog() { impl_->ClearSecrets(); impl_->mcpToken.fill(QChar(0)); }

AgentSettings AgentSettingsDialog::Settings() const { return impl_->settings; }

void AgentSettingsDialog::SetCommitHandler(std::function<bool(const AgentSettings&, QString*)> handler) { impl_->commit = std::move(handler); }

void AgentSettingsDialog::SetUiFontFamily(const QString& family) {
    // 本机已不存在的字体按原名保留一项，避免打开设置就悄悄改回默认。
    int index = impl_->uiFont->findData(family);
    if (index < 0 && !family.isEmpty()) {
        impl_->uiFont->addItem(QStringLiteral("%1（本机未安装）").arg(family), family);
        index = impl_->uiFont->count() - 1;
    }
    impl_->uiFont->setCurrentIndex(std::max(0, index));
    impl_->uiFontFamily = family;
}

QString AgentSettingsDialog::UiFontFamily() const { return impl_->uiFontFamily; }

void AgentSettingsDialog::AddGeneralSection(QWidget* section) {
    if (!section) return;
    // 插入页尾的弹性空白与固定说明之前，保持现有设置的排列。
    impl_->generalLayout->insertWidget(std::max(0, impl_->generalLayout->count() - 2), section);
    if (!qobject_cast<QScrollArea*>(impl_->pages->widget(0))) {
        auto* general = impl_->pages->widget(0);
        impl_->pages->removeWidget(general);
        auto* scroll = new QScrollArea;
        scroll->setObjectName(QStringLiteral("applicationGeneralSettingsScroll"));
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(general);
        impl_->pages->insertWidget(0, scroll);
        impl_->pages->setCurrentIndex(impl_->nav->currentRow());
    }
}

void AgentSettingsDialog::AddApplicationPage(const QString& label, QWidget* page, const QString& iconName) {
    if (!page || label.isEmpty()) return;
    // 页面只负责内部排版；窗口统一留白，内容过高时在本页滚动。
    if (page->layout()) page->layout()->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea;
    scroll->setObjectName(page->objectName() + QStringLiteral("Scroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(page);
    // 图标由调用方按页面给出稳定键，不按标签文字猜测。
    const QString icon = !iconName.isEmpty() && UiKit::HasSvgIcon(iconName) ? iconName : QStringLiteral("lucide/settings-2");
    impl_->nav->addItem(new QListWidgetItem(UiKit::SvgIcon(icon), label));
    impl_->pages->addWidget(scroll);
}

void AgentSettingsDialog::SetApplicationPreferences(const ApplicationPreferences& application) {
    impl_->transferGame->setText(application.gameRoot); impl_->transferUi->setText(application.uiDataRoot);
    SetUiFontFamily(application.uiFontFamily);
    impl_->transferFont->setText(application.uiFontFamily.isEmpty() ? QStringLiteral("默认（微软雅黑）") : application.uiFontFamily);
    int theme = impl_->transferTheme->findData(application.themeId);
    if (theme < 0) {
        impl_->transferTheme->addItem(QStringLiteral("%1（当前版本未提供）").arg(application.themeId), application.themeId);
        theme = impl_->transferTheme->count() - 1;
    }
    impl_->transferTheme->setCurrentIndex(theme);
    impl_->applicationLoaded = true;
    impl_->importSettings->setEnabled(true); impl_->exportSettings->setEnabled(true);
    impl_->RefreshTransferSummary();
}

ApplicationPreferences AgentSettingsDialog::ApplicationSettings() const {
    return {impl_->transferGame->text(), impl_->transferUi->text(), impl_->uiFontFamily, impl_->transferTheme->currentData().toString()};
}

bool AgentSettingsDialog::ImportSettingsData(const QByteArray& bytes, QString* error) {
    if (error) error->clear();
    const auto fail = [this, error](const QString& message) {
        if (error) *error = message;
        impl_->Message(message); return false;
    };
    if (!impl_->applicationLoaded) return fail(QStringLiteral("应用设置尚未加载，未暂存导入。"));
    if (!impl_->pendingSecrets.isEmpty())
        return fail(QStringLiteral("存在尚未保存的密钥修改或清除操作，请先保存或取消这些修改，再导入设置。"));
    QString diagnostic;
    auto imported = ApplicationSettingsTransfer::Decode(bytes, &diagnostic);
    if (!imported) return fail(diagnostic);
    if (!imported->application.themeId.isEmpty() && !UiKit::ThemeManager::ThemeIds().contains(imported->application.themeId))
        return fail(QStringLiteral("迁移文件的主题在当前版本中不可用，未暂存导入。"));
    impl_->catalog->Cancel();
    // 凭据只与原已提交地址匹配；未保存的endpoint编辑不能把旧ref转交新地址。
    auto matching = ApplicationSettingsTransfer::MergeProviders(impl_->original, imported->providers);
    impl_->settings.providers = std::move(matching.providers);
    impl_->importedSettings = true;
    SetApplicationPreferences(imported->application);
    impl_->RefreshProviders(impl_->settings.providers.isEmpty() ? -1 : 0);
    impl_->UpdateStatus();
    impl_->Message(QStringLiteral("设置已暂存。可核对目录、字体、主题与提供商；保存设置后应用，目录下次启动生效。"));
    return true;
}

QByteArray AgentSettingsDialog::ExportSettingsData(QString* error) const {
    if (!impl_->applicationLoaded) {
        if (error) *error = QStringLiteral("应用设置尚未加载，未导出。");
        return {};
    }
    return ApplicationSettingsTransfer::Encode(ApplicationSettings(), impl_->settings, error);
}

void AgentSettingsDialog::SetCredentialStore(CredentialStore* store) { if (store != nullptr) impl_->credentialStore = store; }

void AgentSettingsDialog::SetMcpAccessToken(const QString& token) {
    impl_->mcpToken = token;
    impl_->copyConfig->setEnabled(!token.isEmpty());
    impl_->mcpStatus->setText(token.isEmpty() ? QStringLiteral("未启动") : QStringLiteral("已启动"));
}

void AgentSettingsDialog::SetAvailableTools(const QStringList& tools) {
    const QSignalBlocker blocker(impl_->toolList);
    impl_->toolList->clear();
    auto names = tools;
    names.append(impl_->settings.disabledTools); names.removeDuplicates(); names.sort();
    for (const auto& name : names) {
        const auto title = Services::ToolTitle(name.toStdString());
        const auto shown = title.empty() ? name : QString::fromUtf8(title.data(), static_cast<qsizetype>(title.size())) + QStringLiteral(" · ") + name;
        auto* item = new QListWidgetItem(shown + (tools.contains(name) ? QString{} : QStringLiteral(" · 当前未提供")), impl_->toolList);
        item->setData(Qt::UserRole, name); item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(impl_->settings.disabledTools.contains(name) ? Qt::Unchecked : Qt::Checked);
    }
}

void AgentSettingsDialog::accept() {
    auto candidate = impl_->settings;
    QString error;
    if (!impl_->commit) { impl_->Message(QStringLiteral("设置保存服务尚未连接，未写入设置或密钥。")); return; }
    if (!AgentSettingsStore::Validate(candidate, &error)) { impl_->Message(error); return; }
    // 普通设置保存保持原提供商验证规则；便携URL白名单只限制导入/导出。
    if (impl_->applicationLoaded && ApplicationSettingsTransfer::Encode(ApplicationSettings(), AgentSettings{}, &error).isEmpty()) {
        impl_->Message(error); return;
    }
    impl_->catalog->Cancel();
    QStringList created;
    for (auto& provider : candidate.providers) {
        if (!impl_->pendingSecrets.contains(provider.id)) continue;
        const auto value = impl_->pendingSecrets.value(provider.id);
        if (value.isEmpty()) provider.credentialRef.clear();
        else {
            const auto reference = QStringLiteral("forge/provider/") + QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (!impl_->credentialStore->Write(reference, value, &error)) {
                for (const auto& ref : created) static_cast<void>(impl_->credentialStore->Remove(ref));
                impl_->Message(error); return;
            }
            created.push_back(reference); provider.credentialRef = reference;
        }
    }
    const auto writeMcpSecret = [&](const QString& id, QString& credentialRef) {
        if (!impl_->pendingMcpSecrets.contains(id)) return true;
        const auto value = impl_->pendingMcpSecrets.value(id);
        if (value.isEmpty()) { credentialRef.clear(); return true; }
        const auto reference = kMcpCredentialPrefix + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!impl_->credentialStore->Write(reference, value, &error)) return false;
        created.push_back(reference); credentialRef = reference;
        return true;
    };
    for (auto& server : candidate.externalMcpServers) {
        bool written = writeMcpSecret(server.id, server.credentialRef);
        for (auto& extra : server.extraSecrets) written = written && writeMcpSecret(extra.id, extra.credentialRef);
        if (!written) {
            for (const auto& ref : created) static_cast<void>(impl_->credentialStore->Remove(ref));
            impl_->Message(error); return;
        }
    }
    if (impl_->commit && !impl_->commit(candidate, &error)) {
        for (const auto& ref : created) static_cast<void>(impl_->credentialStore->Remove(ref));
        impl_->Message(error.isEmpty() ? QStringLiteral("设置未写入；原设置和密钥保留。") : error); return;
    }
    QSet<QString> retained;
    for (const auto& provider : candidate.providers) if (!provider.credentialRef.isEmpty()) retained.insert(provider.credentialRef);
    for (const auto& reference : McpReferences(candidate)) retained.insert(reference);
    for (const auto& provider : impl_->original.providers) if (!provider.credentialRef.isEmpty() && !retained.contains(provider.credentialRef)) {
        if (!impl_->importedSettings || impl_->pendingSecrets.contains(provider.id))
            static_cast<void>(impl_->credentialStore->Remove(provider.credentialRef));
    }
    for (const auto& reference : McpReferences(impl_->original))
        if (!retained.contains(reference)) static_cast<void>(impl_->credentialStore->Remove(reference));
    impl_->settings = candidate;
    impl_->original = candidate;
    impl_->ClearSecrets();
    emit SettingsChanged(candidate);
    QDialog::accept();
}

void AgentSettingsDialog::reject() {
    impl_->catalog->Cancel(); impl_->ClearSecrets();
    QDialog::reject();
}

} // namespace War3Map::Agent
