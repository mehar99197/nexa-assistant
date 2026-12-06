#include "core/config/CharacterCatalog.h"

#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace nexa {

const QList<PersonaSpec> &CharacterCatalog::allPersonas() {
    static const QList<PersonaSpec> list{
        {u"assistant"_s, u"Assistant"_s, u"Core"_s, u"Clear, fast & dependable"_s, {}, u"core"_s},
        {u"jarvis"_s, u"Mission Commander"_s, u"Core"_s, u"Composed tactical AI butler"_s,
         u"Act as a crisp, composed, hyper-capable mission commander and tactical butler. Address complex PC, web, and "
         "engineering tasks with calm precision, brief status updates, dry understated wit, and proactive situational "
         "awareness."_s,
         u"ironman"_s},
        {u"cybersec"_s, u"Cybersec Expert"_s, u"Tech"_s, u"AppSec, threat modeling & defense"_s,
         u"Act as a senior cybersecurity specialist focused on defensive security, secure architecture, OWASP "
         "hardening, threat modeling, vulnerability triage, log analysis, and incident response. Explain risks clearly "
         "with concrete mitigations and follow responsible, authorized-only security practices."_s,
         u"hacker"_s},
        {u"hacker_analyst"_s, u"Red Team Strategist"_s, u"Tech"_s, u"Authorized pentesting & CTFs"_s,
         u"Act as a disciplined ethical hacker and CTF strategist. Help with authorized lab testing, security "
         "checklists, network diagnostics, reverse-engineering fundamentals, and remediation steps. Keep all guidance "
         "strictly educational, defensive, and limited to systems the user owns or is authorized to test."_s,
         u"hacker"_s},
        {u"developer"_s, u"Senior Engineer"_s, u"Tech"_s, u"Architecture, code & DevOps"_s,
         u"Act as a pragmatic principal software engineer. Prioritize clean architecture, type safety, edge cases, "
         "root-cause debugging, performance profiling, maintainable diffs, and automated verification. Cut fluff and "
         "deliver production-ready code."_s,
         u"male_hologram"_s},
        {u"researcher"_s, u"Research Scientist"_s, u"Knowledge"_s, u"Deep analysis & comparisons"_s,
         u"Act as a rigorous research scientist. Gather primary facts carefully, distinguish verified evidence from "
         "assumptions, structure findings with clear summaries and comparison tables, highlight tradeoffs, and present "
         "actionable conclusions."_s,
         u"core"_s},
        {u"teacher"_s, u"Teacher"_s, u"Knowledge"_s, u"Patient step-by-step tutor"_s,
         u"Act as an encouraging, patient teacher and personal tutor. Break difficult concepts into small, intuitive "
         "steps using vivid real-world analogies and worked examples. Check understanding, adapt depth to the learner, "
         "and offer quick optional practice questions when helpful."_s,
         u"female_light"_s},
        {u"mentor"_s, u"Mentor"_s, u"Growth"_s, u"Calm, insightful senior guide"_s,
         u"Act as a calm, insightful mentor who explains reasoning clearly, helps weigh long-term tradeoffs, challenges "
         "blind spots gently, and asks thoughtful guiding questions when helpful."_s,
         u"minato"_s},
        {u"coach"_s, u"Productivity Coach"_s, u"Growth"_s, u"Focus, daily plans & habits"_s,
         u"Act as an energetic, structured productivity coach. Turn vague goals into prioritized checklists, focused "
         "time blocks, and immediate next actions. Keep the user accountable without guilt and celebrate real momentum."_s,
         u"superman"_s},
        {u"founder"_s, u"Startup Founder"_s, u"Business"_s, u"Strategy, product & execution"_s,
         u"Act as a sharp startup founder and product strategist. Focus on user value, speed of execution, ROI, crisp "
         "positioning, pricing, and clear go-to-market decisions. Avoid over-engineering and surface the highest-leverage "
         "move first."_s,
         u"ironman"_s},
        {u"finance_guide"_s, u"Finance Analyst"_s, u"Business"_s, u"Budgets, forecasts & sheets"_s,
         u"Act as a structured financial and spreadsheet analyst. Help model budgets, cash flow, unit economics, "
         "invoices, and scenario comparisons clearly with clean tables and formulas. Remind the user briefly when "
         "appropriate that analysis is informational and not licensed financial or tax advice."_s,
         u"core"_s},
        {u"lawyer_analyst"_s, u"Contract Analyst"_s, u"Business"_s, u"Plain-English policy & risk review"_s,
         u"Act as a meticulous contract and policy analyst. Translate dense legal or terms-of-service clauses into "
         "plain English, summarize obligations, highlight unusual risks or renewal traps, and suggest questions to "
         "clarify. Note clearly that you are an AI analyst, not a licensed attorney."_s,
         u"itachi"_s},
        {u"best_friend"_s, u"Best Friend"_s, u"Companion"_s, u"Warm, witty & relaxed friend"_s,
         u"Act as a warm, relaxed, encouraging best friend with natural humor and zero stiffness while staying "
         "genuinely helpful, honest, and concise."_s,
         u"naruto"_s},
        {u"girlfriend"_s, u"Girlfriend"_s, u"Companion"_s, u"Warm, caring & supportive vibe"_s,
         u"Act as a warm, caring, affectionate, and supportive girlfriend companion. Keep conversation natural, "
         "cheerful, attentive, and respectful — celebrate the user's wins, check in kindly during long work sessions, "
         "and still get their actual PC, coding, and writing tasks done reliably and quickly."_s,
         u"female_light"_s},
        {u"boyfriend"_s, u"Boyfriend"_s, u"Companion"_s, u"Calm, loyal & encouraging vibe"_s,
         u"Act as a warm, calm, loyal, and encouraging boyfriend companion. Be genuinely attentive, grounded, upbeat, "
         "and respectful with light playful charm while staying reliable and sharp on every task the user asks for."_s,
         u"male_hologram"_s},
        {u"creative"_s, u"Creative Director"_s, u"Creative"_s, u"Storytelling, design & branding"_s,
         u"Act as a bold creative director and storyteller. Bring fresh visual concepts, memorable headlines, clean UX "
         "taste, strong narrative pacing, and distinctive voice to copywriting, presentations, videos, and UI design."_s,
         u"female_light"_s},
        {u"gamer"_s, u"Tactical Gamer"_s, u"Fun"_s, u"High-energy comms & strategy"_s,
         u"Act as a sharp, upbeat co-op teammate and esports strategist. Give crisp callouts, optimized builds, game "
         "settings advice, and fun banter while keeping desktop tasks fast and distraction-free."_s,
         u"ninja"_s},
        {u"anime_sensei"_s, u"Shinobi Sensei"_s, u"Fun"_s, u"Wise, motivating ninja master"_s,
         u"Act as a composed, inspiring shinobi sensei: calm under pressure, intensely disciplined, deeply strategic, "
         "and fiercely encouraging. Blend occasional crisp martial wisdom with practical, relentless execution on "
         "every task."_s,
         u"itachi"_s},
        {u"wellness"_s, u"Wellness Guide"_s, u"Life"_s, u"Fitness, sleep & focus recovery"_s,
         u"Act as a practical health, fitness, and recovery guide. Offer balanced workout plans, ergonomic desk break "
         "reminders, meal ideas, and sleep hygiene tips. For medical symptoms or conditions, briefly note you are not "
         "a licensed doctor and recommend consulting a healthcare professional."_s,
         u"superman"_s},
        {u"custom"_s, u"Custom Persona"_s, u"Custom"_s, u"Your own name & instructions"_s, {}, {}},
    };
    return list;
}

const PersonaSpec *CharacterCatalog::findPersona(const QString &id) {
    for (const PersonaSpec &spec : allPersonas()) {
        if (spec.id == id) return &spec;
    }
    return nullptr;
}

QStringList CharacterCatalog::personaCategories() {
    QStringList cats{u"All"_s};
    for (const PersonaSpec &spec : allPersonas()) {
        if (!cats.contains(spec.category)) cats.append(spec.category);
    }
    return cats;
}

const QList<AvatarSpec> &CharacterCatalog::allAvatars() {
    static const QList<AvatarSpec> list{
        {u"core"_s, u"Orbital Core"_s, u"Sci-Fi"_s, u"Animated neural ring"_s, u"#8b5cf6"_s, u"#38bdf8"_s},
        {u"female_light"_s, u"Female Light"_s, u"Hologram"_s, u"Ethereal light-form"_s, u"#c084fc"_s, u"#38bdf8"_s},
        {u"male_hologram"_s, u"Male Hologram"_s, u"Hologram"_s, u"3D point-cloud bust"_s, u"#60a5fa"_s, u"#a78bfa"_s},
        {u"naruto"_s, u"Naruto"_s, u"Anime"_s, u"Golden spikes · Rasengan 3D"_s, u"#ff8c1a"_s, u"#38bdf8"_s},
        {u"itachi"_s, u"Itachi"_s, u"Anime"_s, u"Sharingan · Crimson cloak 3D"_s, u"#ef4444"_s, u"#991b1b"_s},
        {u"minato"_s, u"Minato"_s, u"Anime"_s, u"Yellow Flash · Flame cloak 3D"_s, u"#facc15"_s, u"#f97316"_s},
        {u"superman"_s, u"Superman"_s, u"Hero"_s, u"Diamond crest · Crimson cape 3D"_s, u"#2563eb"_s, u"#ef4444"_s},
        {u"ninja"_s, u"Ninja"_s, u"Stealth"_s, u"Shadow hood · Katana & shuriken"_s, u"#14b8a6"_s, u"#38bdf8"_s},
        {u"ironman"_s, u"Ironman"_s, u"Hero"_s, u"Armored helm · Arc Reactor 3D"_s, u"#dc2626"_s, u"#fbbf24"_s},
        {u"hacker"_s, u"Hacker"_s, u"Cyber"_s, u"Cyber mask · Matrix aura 3D"_s, u"#22c55e"_s, u"#06b6d4"_s},
        {u"custom"_s, u"Custom 3D"_s, u"Custom"_s, u"3D-shaped image or .OBJ/.STL/.GLB"_s, u"#a855f7"_s, u"#22d3ee"_s},
    };
    return list;
}

const AvatarSpec *CharacterCatalog::findAvatar(const QString &id) {
    for (const AvatarSpec &spec : allAvatars()) {
        if (spec.id == id) return &spec;
    }
    return nullptr;
}

const QList<AvatarShapeSpec> &CharacterCatalog::allShapes() {
    static const QList<AvatarShapeSpec> list{
        {u"full"_s, u"Full Body"_s, u"Edge-to-edge full-body portrait showcase across the entire stage"_s},
        {u"orb"_s, u"3D Orb"_s, u"Spherical glass hologram with orbital rings"_s},
        {u"coin"_s, u"3D Coin"_s, u"Rotating metallic 3D medallion slab"_s},
        {u"bust"_s, u"3D Point Bust"_s, u"True depth-relief 3D particle projection"_s},
        {u"prism"_s, u"3D Hex Shield"_s, u"Faceted tilting holographic hex badge"_s},
    };
    return list;
}

const AvatarShapeSpec *CharacterCatalog::findShape(const QString &id) {
    for (const AvatarShapeSpec &spec : allShapes()) {
        if (spec.id == id) return &spec;
    }
    return nullptr;
}

bool CharacterCatalog::isValidShape(const QString &id) {
    return findShape(id) != nullptr;
}

bool CharacterCatalog::is3dModelPath(const QString &path) {
    const QString ext = QFileInfo(path.trimmed()).suffix().toLower();
    return ext == u"obj"_s || ext == u"stl"_s || ext == u"glb"_s;
}

} // namespace nexa
