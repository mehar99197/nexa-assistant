#include "core/notes/NotesTools.h"

#include "core/notes/NotesStore.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"

#include <QJsonObject>

using namespace Qt::StringLiterals;

namespace nexa {

void registerNotesTools(ToolRegistry &registry, NotesStore *notes) {
    if (!notes) return;
    using namespace toolargs;

    registry.add(std::make_unique<FunctionTool>(
        ToolSpec{u"add_note"_s,
                 u"Add a note or to-do item to the user's Notes panel (synced with Phone Remote)."_s,
                 schema::object(
                     {{u"text"_s, schema::string(u"The note or task text."_s)},
                      {u"todo"_s, schema::boolean(u"True for a checkable to-do item, false for a plain note."_s)}},
                     {u"text"_s}),
                 true},
        [notes](const QJsonObject &arguments, ITool::Done done) {
            const Result<QString> noteText = requiredString(arguments, u"text"_s);
            if (!noteText) {
                done(noteText.error());
                return;
            }
            const bool todo = boolArg(arguments, u"todo"_s).value_or(true);
            const Result<NoteItem> added = notes->add(noteText.value(), todo);
            if (!added) {
                done(added.error());
                return;
            }
            done(text(u"Added %1: %2"_s.arg(todo ? u"to-do"_s : u"note"_s, added.value().text)));
        }));

    registry.add(std::make_unique<FunctionTool>(
        ToolSpec{u"list_notes"_s,
                 u"List the user's current notes and to-do items."_s,
                 schema::object(),
                 false},
        [notes](const QJsonObject &, ITool::Done done) {
            if (notes->items().isEmpty()) {
                done(text(u"No notes or to-do items yet."_s));
                return;
            }
            QStringList lines;
            for (const NoteItem &item : notes->items()) {
                const QString mark = item.isTodo ? (item.done ? u"[x]"_s : u"[ ]"_s) : u"•"_s;
                lines.append(u"%1 %2 (id: %3)"_s.arg(mark, item.text, item.id));
            }
            done(text(lines.join(u'\n')));
        }));

    registry.add(std::make_unique<FunctionTool>(
        ToolSpec{u"complete_todo"_s,
                 u"Mark a to-do item done or undone by id or exact text."_s,
                 schema::object(
                     {{u"id"_s, schema::string(u"Item id or exact text."_s)},
                      {u"done"_s, schema::boolean(u"True to mark complete, false to reopen."_s)}},
                     {u"id"_s}),
                 true},
        [notes](const QJsonObject &arguments, ITool::Done done) {
            const Result<QString> id = requiredString(arguments, u"id"_s);
            if (!id) {
                done(id.error());
                return;
            }
            const bool completed = boolArg(arguments, u"done"_s).value_or(true);
            const Result<bool> updated = notes->setDone(id.value(), completed);
            if (!updated) {
                done(updated.error());
                return;
            }
            done(text(completed ? u"Marked as done."_s : u"Marked as open."_s));
        }));

    registry.add(std::make_unique<FunctionTool>(
        ToolSpec{u"delete_note"_s,
                 u"Remove a note or to-do item by id or exact text."_s,
                 schema::object({{u"id"_s, schema::string(u"Item id or exact text."_s)}}, {u"id"_s}),
                 true},
        [notes](const QJsonObject &arguments, ITool::Done done) {
            const Result<QString> id = requiredString(arguments, u"id"_s);
            if (!id) {
                done(id.error());
                return;
            }
            const Result<void> removed = notes->remove(id.value());
            if (!removed) {
                done(removed.error());
                return;
            }
            done(text(u"Removed note."_s));
        }));
}

} // namespace nexa
