#pragma once

#include "core/Result.h"
#include "core/config/Config.h"
#include "core/memory/MemoryStore.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;

namespace nexa {

// Settings → Memory: whether Nexa remembers, whether it may save what it learns on its own, and
// every fact it holds — to read, correct, pin/unpin, categorize, delete or add. The edits reach the
// memory on OK, applied to it as it is then (applyEdits), so what the model saved meanwhile is kept.
class MemorySettingsPage : public QWidget {
    Q_OBJECT
public:
    MemorySettingsPage(const MemoryConfig &config, MemoryStore *memory, QWidget *parent = nullptr);

    void store(MemoryConfig &config) const;
    Result<void> applyEdits() const;
    MemoryStore::Edits edits() const;

private:
    void showCount();
    void syncItemControls();

    MemoryStore *memory_;
    QList<MemoryEntry> shown_;          // what the list opened with
    QStringList removed_;
    QCheckBox *enabled_{nullptr};
    QCheckBox *learn_{nullptr};
    QListWidget *list_{nullptr};
    QPushButton *pinButton_{nullptr};
    QComboBox *categoryCombo_{nullptr};
    QLabel *count_{nullptr};
};

} // namespace nexa
