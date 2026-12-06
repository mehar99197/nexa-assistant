// core/notes: NotesStore persistence + NotesTools registration and execution.

#include "core/notes/NotesStore.h"
#include "core/notes/NotesTools.h"
#include "core/tools/ToolRegistry.h"

#include "QtStringMakers.h"

#include <QJsonObject>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("NotesStore adds, completes, removes, clears completed, and persists to disk") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(u"notes.json"_s);

    NotesStore store(path);
    REQUIRE(store.load().isOk());
    CHECK(store.items().isEmpty());

    const auto a = store.add(u"Review PR #42"_s, true);
    const auto b = store.add(u"Buy espresso beans"_s, true);
    REQUIRE(a.isOk());
    REQUIRE(b.isOk());
    CHECK(store.items().size() == 2);
    CHECK(store.toJsonArray().size() == 2);

    // NotesStore prepends newest entries first: index 0 is "Buy espresso beans", index 1 is "Review PR #42".
    REQUIRE(store.setDone(a.value().id, true).isOk());
    CHECK(store.items().at(1).done);

    // Reload from disk.
    NotesStore reloaded(path);
    REQUIRE(reloaded.load().isOk());
    REQUIRE(reloaded.items().size() == 2);
    CHECK(reloaded.items().at(1).text == u"Review PR #42"_s);
    CHECK(reloaded.items().at(1).done);

    REQUIRE(reloaded.clearCompleted().isOk());
    REQUIRE(reloaded.items().size() == 1);
    CHECK(reloaded.items().first().text == u"Buy espresso beans"_s);

    REQUIRE(reloaded.remove(reloaded.items().first().id).isOk());
    CHECK(reloaded.items().isEmpty());
}

TEST_CASE("NotesTools register and execute against NotesStore") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    NotesStore store(dir.filePath(u"notes.json"_s));
    ToolRegistry registry;
    registerNotesTools(registry, &store);

    REQUIRE(registry.contains(u"add_note"_s));
    REQUIRE(registry.contains(u"list_notes"_s));
    REQUIRE(registry.contains(u"complete_todo"_s));
    REQUIRE(registry.contains(u"delete_note"_s));

    QString out;
    registry.find(u"add_note"_s)->invoke(QJsonObject{{u"text"_s, u"Call Mom"_s}, {u"todo"_s, true}},
                                         [&out](Result<ToolResult> r) {
                                             REQUIRE(r.isOk());
                                             out = r.value().text;
                                         });
    CHECK(out.contains(u"Call Mom"_s));
    REQUIRE(store.items().size() == 1);

    registry.find(u"complete_todo"_s)->invoke(QJsonObject{{u"id"_s, store.items().first().id}},
                                              [&out](Result<ToolResult> r) {
                                                  REQUIRE(r.isOk());
                                                  out = r.value().text;
                                              });
    CHECK(store.items().first().done);
}
