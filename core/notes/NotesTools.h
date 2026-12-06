#pragma once

namespace nexa {

class NotesStore;
class ToolRegistry;

// Registers add_note, list_notes, complete_todo and delete_note tools for the Notes & To-do panel.
void registerNotesTools(ToolRegistry &registry, NotesStore *notes);

} // namespace nexa
