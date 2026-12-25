#include "app/MemorySettingsPage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kCategoryRole = Qt::UserRole + 1;
constexpr int kPinnedRole = Qt::UserRole + 2;

QString buildTooltip(const QString &origin, const QDateTime &updated, const QString &category, bool pinned) {
    QStringList parts;
    parts.append(origin == u"learned"_s ? QObject::tr("learned by Nexa") : QObject::tr("you asked"));
    if (!category.isEmpty()) parts.append(QObject::tr("category: %1").arg(category));
    if (pinned) parts.append(QObject::tr("pinned"));
    if (updated.isValid()) parts.append(updated.toString(u"d MMM yyyy, HH:mm"_s));
    return parts.join(u" · "_s);
}

QListWidgetItem *itemFor(const QString &text, const QString &id, const QString &category, bool pinned,
                         const QString &tooltip, QListWidget *list) {
    auto *item = new QListWidgetItem(text, list);
    item->setData(kIdRole, id);
    item->setData(kCategoryRole, MemoryStore::normalizeCategory(category));
    item->setData(kPinnedRole, pinned);
    item->setToolTip(tooltip);
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    return item;
}

} // namespace

MemorySettingsPage::MemorySettingsPage(const MemoryConfig &config, MemoryStore *memory, QWidget *parent)
    : QWidget(parent), memory_(memory) {
    enabled_ = new QCheckBox(tr("Remember things about me between conversations"), this);
    enabled_->setChecked(config.enabled);
    learn_ = new QCheckBox(tr("Let Nexa save what it learns on its own (otherwise only what I ask it to remember)"), this);
    learn_->setChecked(config.learn);
    learn_->setEnabled(config.enabled);
    connect(enabled_, &QCheckBox::toggled, learn_, &QCheckBox::setEnabled);

    list_ = new QListWidget(this);
    list_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    list_->setWordWrap(true);
    if (memory_) {
        shown_ = memory_->entries();
        for (const MemoryEntry &entry : shown_) {
            itemFor(entry.text, entry.id, entry.category, entry.pinned,
                    buildTooltip(entry.origin, entry.updated, entry.category, entry.pinned), list_);
        }
    }

    auto *add = new QPushButton(tr("&Add"), this);
    auto *remove = new QPushButton(tr("&Delete"), this);
    pinButton_ = new QPushButton(tr("&Pin"), this);
    pinButton_->setCheckable(true);
    categoryCombo_ = new QComboBox(this);
    for (const QString &cat : MemoryStore::standardCategories()) {
        categoryCombo_->addItem(cat, cat);
    }
    auto *clear = new QPushButton(tr("Clear &all"), this);
    // Enter is the dialog's OK, never a delete: Delete moves on to the next fact and keeps the focus.
    remove->setAutoDefault(false);
    pinButton_->setAutoDefault(false);
    clear->setAutoDefault(false);

    connect(list_, &QListWidget::currentItemChanged, this, [this] { syncItemControls(); });
    connect(pinButton_, &QPushButton::clicked, this, [this](bool checked) {
        if (QListWidgetItem *cur = list_->currentItem()) {
            cur->setData(kPinnedRole, checked);
            pinButton_->setText(checked ? tr("Un&pin") : tr("&Pin"));
        }
    });
    connect(categoryCombo_, &QComboBox::currentIndexChanged, this, [this] {
        if (QListWidgetItem *cur = list_->currentItem()) {
            cur->setData(kCategoryRole, categoryCombo_->currentData().toString());
        }
    });

    connect(add, &QPushButton::clicked, this, [this] {
        QListWidgetItem *item = itemFor(QString(), QString(), u"general"_s, false, tr("new"), list_);
        list_->setCurrentItem(item);
        list_->editItem(item);
        showCount();
        syncItemControls();
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        for (QListWidgetItem *item : list_->selectedItems()) {
            const QString id = item->data(kIdRole).toString();
            if (!id.isEmpty()) removed_.append(id);
            delete item;
        }
        showCount();
        syncItemControls();
    });
    connect(clear, &QPushButton::clicked, this, [this] {
        if (list_->count() == 0) return;
        if (QMessageBox::question(this, tr("Clear memory"), tr("Forget all %n thing(s) Nexa remembers about you?", nullptr,
                                                                list_->count()))
            != QMessageBox::Yes) {
            return;
        }
        while (list_->count() > 0) {
            QListWidgetItem *item = list_->takeItem(0);
            if (const QString id = item->data(kIdRole).toString(); !id.isEmpty()) removed_.append(id);
            delete item;
        }
        showCount();
        syncItemControls();
    });
    for (QPushButton *button : {add, remove, pinButton_, clear}) button->setEnabled(memory_ != nullptr);
    categoryCombo_->setEnabled(memory_ != nullptr);

    count_ = new QLabel(this);
    count_->setWordWrap(true);
    showCount();
    syncItemControls();

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addWidget(pinButton_);
    buttons->addWidget(new QLabel(tr("Category:"), this));
    buttons->addWidget(categoryCombo_);
    buttons->addStretch(1);
    buttons->addWidget(clear);

    auto *help = new QLabel(
        tr("Say \"remember that …\" or \"forget that …\", or ask \"what do you know about me?\". Pinned facts always "
           "stay at the top of the prompt budget; remaining facts rank per request by BM25 relevance. Nexa never keeps "
           "passwords, PINs, keys or card numbers. Double-click a line to correct it; changes take effect on OK."),
        this);
    help->setWordWrap(true);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(enabled_);
    layout->addWidget(learn_);
    layout->addWidget(list_, 1);
    layout->addLayout(buttons);
    layout->addWidget(count_);
    layout->addSpacing(6);
    layout->addWidget(help);
}

void MemorySettingsPage::syncItemControls() {
    const QListWidgetItem *cur = list_ ? list_->currentItem() : nullptr;
    const bool hasCur = memory_ != nullptr && cur != nullptr;
    if (pinButton_) {
        const QSignalBlocker b(pinButton_);
        const bool pinned = hasCur && cur->data(kPinnedRole).toBool();
        pinButton_->setEnabled(hasCur);
        pinButton_->setChecked(pinned);
        pinButton_->setText(pinned ? tr("Un&pin") : tr("&Pin"));
    }
    if (categoryCombo_) {
        const QSignalBlocker b(categoryCombo_);
        categoryCombo_->setEnabled(hasCur);
        if (hasCur) {
            const QString cat = MemoryStore::normalizeCategory(cur->data(kCategoryRole).toString());
            int idx = categoryCombo_->findData(cat);
            if (idx < 0) {
                categoryCombo_->addItem(cat, cat);
                idx = categoryCombo_->count() - 1;
            }
            categoryCombo_->setCurrentIndex(idx);
        }
    }
}

void MemorySettingsPage::showCount() {
    count_->setText(memory_ ? tr("%n thing(s) remembered · kept in %1", nullptr, list_->count()).arg(MemoryStore::defaultPath())
                            : tr("Memory is not available in this copy."));
}

void MemorySettingsPage::store(MemoryConfig &config) const {
    config.enabled = enabled_->isChecked();
    config.learn = learn_->isChecked();
}

MemoryStore::Edits MemorySettingsPage::edits() const {
    MemoryStore::Edits edits;
    edits.removed = removed_;
    for (int row = 0; row < list_->count(); ++row) {
        const QListWidgetItem *item = list_->item(row);
        const QString id = item->data(kIdRole).toString();
        const QString text = item->text().simplified();
        const QString cat = MemoryStore::normalizeCategory(item->data(kCategoryRole).toString());
        const bool pinned = item->data(kPinnedRole).toBool();
        if (id.isEmpty()) {
            if (!text.isEmpty()) {
                if (cat == u"general"_s && !pinned) {
                    edits.added.append(text);
                } else {
                    MemoryEntry added;
                    added.text = text;
                    added.category = cat;
                    added.pinned = pinned;
                    edits.addedEntries.append(added);
                }
            }
            continue;
        }
        for (const MemoryEntry &entry : shown_) {
            if (entry.id != id) continue;
            if (text.isEmpty()) {
                edits.removed.append(id);       // emptied: as good as deleted
            } else if (text != entry.text || cat != entry.category || pinned != entry.pinned) {
                MemoryEntry changed = entry;
                changed.text = text;
                changed.category = cat;
                changed.pinned = pinned;
                edits.changed.append(changed);
            }
        }
    }
    return edits;
}

Result<void> MemorySettingsPage::applyEdits() const {
    if (!memory_) return {};
    return memory_->applyEdits(edits());
}

} // namespace nexa
