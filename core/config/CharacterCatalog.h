#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace nexa {

// Built-in conversational character / persona definition (pure metadata + system-prompt voice).
struct PersonaSpec {
    QString id;
    QString name;
    QString category;        // Core | Tech | Knowledge | Growth | Business | Companion | Creative | Fun | Life | Custom
    QString tagline;         // short description shown on cards and Settings combo
    QString systemPrompt;    // injected into AppController::basePrompt (empty for assistant/custom)
    QString suggestedAvatar; // optional companion avatar id hint
};

// Built-in avatar style definition (pure metadata; painted by ui/AvatarRenderer).
struct AvatarSpec {
    QString id;
    QString name;
    QString category;        // Sci-Fi | Hologram | Anime | Hero | Stealth | Cyber | Custom
    QString subtitle;
    QString primaryHex;
    QString secondaryHex;
};

// 3D framing / projection mode for custom uploaded avatars (images & 3D meshes).
struct AvatarShapeSpec {
    QString id;              // orb | coin | bust | prism
    QString name;
    QString subtitle;
};

class CharacterCatalog {
public:
    static const QList<PersonaSpec> &allPersonas();
    static const PersonaSpec *findPersona(const QString &id);
    static QStringList personaCategories();

    static const QList<AvatarSpec> &allAvatars();
    static const AvatarSpec *findAvatar(const QString &id);

    static const QList<AvatarShapeSpec> &allShapes();
    static const AvatarShapeSpec *findShape(const QString &id);
    static bool isValidShape(const QString &id);

    // True for 3D mesh file paths (.obj, .stl, .glb).
    static bool is3dModelPath(const QString &path);
};

} // namespace nexa
