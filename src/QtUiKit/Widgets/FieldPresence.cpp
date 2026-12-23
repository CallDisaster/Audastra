#include "Widgets/FieldPresence.h"

#include "Widgets/PlainToolTip.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QHelpEvent>
#include <QItemSelectionModel>
#include <QPainter>

#include <algorithm>
#include <utility>

namespace War3Map::UiKit {
namespace {
constexpr int kOverlap = 5; // 几个头像叠着放

class TableStay final : public QObject {
public:
    TableStay(QAbstractItemView& view, QWidget& scope, FieldPresence* presence, std::function<std::optional<FieldPlace>(const QModelIndex&)> cell)
        : QObject(&view), view_(view), scope_(&scope), cell_(std::move(cell)), stay_(presence, std::nullopt) {
        view.installEventFilter(this);
        connect(qApp, &QApplication::focusChanged, this, [this] { Update(); });
        connect(view.selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { Update(); });
        connect(view.model(), &QAbstractItemModel::modelReset, this, [this] { Update(); });
    }

private:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show) Update();
        else if (event->type() == QEvent::Hide) stay_.Set(std::nullopt);
        return QObject::eventFilter(watched, event);
    }
    void Update() {
        auto place = view_.isVisible() && view_.currentIndex().isValid() ? cell_(view_.currentIndex()) : std::nullopt;
        if (place) place->editing = Editing();
        stay_.Set(std::move(place));
    }
    [[nodiscard]] bool Editing() const {
        const auto* focus = QApplication::focusWidget();
        if (!focus || !scope_) return false;
        if (view_.viewport()->isAncestorOf(focus)) return true;
        if (focus->window() == view_.window()) return false;
        for (const auto* widget = focus; widget; widget = widget->parentWidget()) if (widget == scope_) return true;
        return false;
    }

    QAbstractItemView& view_;
    QPointer<QWidget> scope_;
    std::function<std::optional<FieldPlace>(const QModelIndex&)> cell_;
    FieldPresence::Stay stay_;
};
} // namespace

bool FieldPlace::SameCell(const FieldPlace& other) const {
    return module == other.module && kind == other.kind && container == other.container && id == other.id && field == other.field;
}

// ---- 谁停在哪里 ----
FieldPresence::Stay::Stay(FieldPresence* presence, std::optional<FieldPlace> place, QObject* parent) : QObject(parent), presence_(presence) {
    if (presence_) presence_->stays_.push_back(this);
    Set(std::move(place));
}

FieldPresence::Stay::~Stay() {
    if (!presence_) return;
    std::erase(presence_->stays_, this);
    if (place_) emit presence_->MineChanged();
}

void FieldPresence::Stay::Set(std::optional<FieldPlace> place) {
    if (place_ == place) return;
    place_ = std::move(place);
    if (presence_) emit presence_->MineChanged();
}

void FieldPresence::Stay::Move(std::string field, std::string label) {
    if (!place_) return;
    auto place = *place_;
    place.field = std::move(field);
    place.label = std::move(label);
    Set(std::move(place));
}

const FieldPlace* FieldPresence::Mine(std::string_view module) const {
    for (auto stay = stays_.rbegin(); stay != stays_.rend(); ++stay)
        if ((*stay)->Place() && (*stay)->Place()->module == module) return &*(*stay)->Place();
    return nullptr;
}

void FieldPresence::SetOthers(std::vector<Person> others) {
    if (others.empty() && others_.empty()) return;
    others_ = std::move(others);
    emit OthersChanged();
}

std::vector<const FieldPresence::Person*> FieldPresence::At(const FieldPlace& place) const {
    std::vector<const Person*> found;
    for (const auto& person : others_) if (person.at.SameCell(place)) found.push_back(&person);
    return found;
}

// ---- 头像和外框 ----
class PeopleHere::Frame final : public QWidget {
public:
    explicit Frame(QWidget& framed) : QWidget(&framed) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setGeometry(framed.rect());
    }
    QColor color;

private:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.5));
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 5, 5);
    }
};

PeopleHere::PeopleHere(FieldPresence* presence, FieldPlace place, QWidget* framed, QWidget* parent)
    : QWidget(parent), presence_(presence), place_(std::move(place)), framed_(framed) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    if (framed) framed->installEventFilter(this);
    if (presence) connect(presence, &FieldPresence::OthersChanged, this, &PeopleHere::Refresh);
    hide();
    Refresh();
}

PeopleHere::~PeopleHere() { delete frame_.data(); }

void PeopleHere::SetPlace(FieldPlace place) {
    place_ = std::move(place);
    Refresh();
}

void PeopleHere::Refresh() {
    std::vector<FieldPresence::Person> people;
    if (presence_) for (const auto* person : presence_->At(place_)) people.push_back(*person);
    if (people.empty() && people_.empty()) return;
    people_ = std::move(people);
    updateGeometry();
    setVisible(!people_.empty());
    update();
    if (people_.empty() || !framed_) { delete frame_.data(); return; }
    if (!frame_) frame_ = new Frame(*framed_);
    frame_->color = people_.front().color;
    frame_->show();
    frame_->raise();
    frame_->update();
}

QSize PeopleHere::sizeHint() const {
    if (people_.empty()) return {0, 0};
    const auto badge = people_.front().badge.deviceIndependentSize().toSize();
    return {badge.width() + static_cast<int>(people_.size() - 1) * (badge.width() - kOverlap), badge.height()};
}

QRect PeopleHere::BadgeRect(std::size_t index) const {
    const auto badge = people_[index].badge.deviceIndependentSize().toSize();
    return {QPoint(static_cast<int>(index) * (badge.width() - kOverlap), 0), badge};
}

void PeopleHere::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (std::size_t i = 0; i < people_.size(); ++i) painter.drawPixmap(BadgeRect(i), people_[i].badge);
}

bool PeopleHere::event(QEvent* event) {
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        for (std::size_t i = people_.size(); i-- > 0;)
            if (BadgeRect(i).contains(help->pos())) { ShowPlainToolTip(help->globalPos(), people_[i].name, this); return true; }
    }
    return QWidget::event(event);
}

bool PeopleHere::eventFilter(QObject* watched, QEvent* event) {
    if (watched == framed_ && frame_ && event->type() == QEvent::Resize) frame_->setGeometry(framed_->rect());
    return QWidget::eventFilter(watched, event);
}

void TrackTableCell(QAbstractItemView& view, QWidget& scope, FieldPresence* presence, std::function<std::optional<FieldPlace>(const QModelIndex&)> cell) {
    if (presence) new TableStay(view, scope, presence, std::move(cell));
}

} // namespace War3Map::UiKit
