#include "core/tools/ToolRegistry.h"

#include <algorithm>

namespace nexa {

void ToolRegistry::add(std::unique_ptr<ITool> tool) {
    const QString name = tool->spec().name;
    ITool *raw = tool.get();
    if (const auto it = indexByName_.constFind(name); it != indexByName_.cend()) {
        tools_[*it] = std::move(tool);
    } else {
        indexByName_.insert(name, tools_.size());
        tools_.push_back(std::move(tool));
    }
    byName_.insert(name, raw);
    cacheDirty_ = true;
    ++revision_;
}

void ToolRegistry::remove(const QString &name) {
    const auto it = indexByName_.find(name);
    if (it == indexByName_.end()) return;
    const size_t idx = it.value();
    indexByName_.erase(it);
    byName_.remove(name);
    tools_.erase(tools_.begin() + ptrdiff_t(idx));
    for (size_t i = idx; i < tools_.size(); ++i) {
        indexByName_.insert(tools_[i]->spec().name, i);
    }
    cacheDirty_ = true;
    ++revision_;
}

ITool *ToolRegistry::find(const QString &name) const {
    return byName_.value(name, nullptr);
}

void ToolRegistry::ensureCache() const {
    if (!cacheDirty_) return;
    cachedSpecs_.clear();
    cachedOfferedNames_.clear();
    cachedSpecs_.reserve(qsizetype(tools_.size()));
    cachedOfferedNames_.reserve(qsizetype(tools_.size()));
    for (const auto &tool : tools_) {
        const ToolSpec &spec = tool->spec();
        if (isOffered(spec.name)) {
            cachedSpecs_.append(spec);
            cachedOfferedNames_.insert(spec.name);
        }
    }
    cacheDirty_ = false;
}

QList<ToolSpec> ToolRegistry::specs() const {
    ensureCache();
    return cachedSpecs_;
}

const QSet<QString> &ToolRegistry::offeredNames() const {
    ensureCache();
    return cachedOfferedNames_;
}

void ToolRegistry::withhold(const QString &name, const QString &reason) {
    const QString text = reason.isEmpty() ? QStringLiteral("it is not available now") : reason;
    const auto it = withheld_.constFind(name);
    if (it != withheld_.cend() && it.value() == text) return;
    withheld_.insert(name, text);
    cacheDirty_ = true;
    ++revision_;
}

void ToolRegistry::offer(const QString &name) {
    if (!withheld_.remove(name)) return;
    cacheDirty_ = true;
    ++revision_;
}

void ToolRegistry::cancelAll() {
    for (const auto &tool : tools_) tool->cancel();
}

} // namespace nexa
