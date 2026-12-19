// core/agent/Persona: grounded assistant personas merged with full tool-execution discipline.

#include "core/agent/Persona.h"

#include "QtStringMakers.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("Personas catalogue resolves ids, aliases, cycling and full-control prompt discipline") {
    REQUIRE(Personas::all().size() >= 5);
    CHECK(Personas::resolve(u"unknown-id"_s).id == u"operator"_s);
    CHECK(Personas::resolve(u"companion"_s).name == u"Companion"_s);
    CHECK(Personas::resolve(u"Friendly"_s).id == u"companion"_s);
    CHECK(Personas::resolve(u"Architect"_s).id == u"engineer"_s);
    CHECK(Personas::resolve(u"concise"_s).id == u"tactical"_s);
    CHECK(Personas::resolve(u"coach"_s).id == u"guide"_s);

    CHECK_FALSE(Personas::find(u"nonexistent"_s).has_value());
    REQUIRE(Personas::find(u"tactical"_s).has_value());

    const PersonaSpec &first = Personas::all().first();
    const PersonaSpec &second = Personas::next(first.id);
    CHECK(second.id != first.id);
    const PersonaSpec &wrapped = Personas::next(Personas::all().last().id);
    CHECK(wrapped.id == first.id);

    for (const PersonaSpec &spec : Personas::all()) {
        const QString prompt = Personas::promptSection(spec.id, u"Use clear headings for reports."_s);
        CHECK(prompt.contains(spec.name));
        CHECK(prompt.contains(u"Use clear headings for reports."_s));
        CHECK(prompt.contains(u"merges with full control"_s));
        CHECK(prompt.contains(u"never announce an action and stop"_s));
    }
}
