// The look of the rdesk window and the parts it is made of (Dear ImGui).
#pragma once
#include <imgui.h>

#include <string>

#include "common/clipfiles.h"

namespace rd::ui {

const ImVec4 kDim(0.60f, 0.63f, 0.69f, 1.0f);
const ImVec4 kGreen(0.35f, 0.80f, 0.56f, 1.0f);
const ImVec4 kAmber(0.93f, 0.72f, 0.36f, 1.0f);
const ImVec4 kRed(0.96f, 0.47f, 0.43f, 1.0f);

void setup(float scale);  // colors, sizes and font; once, after ImGui::CreateContext()

// A panel with a title and a short status opposite it. Height 0 = as tall as its contents.
void beginCard(const char* title, const ImVec2& size, const std::string& status, const ImVec4& color);
void endCard();

void caption(const char* text);                           // small, above a field
void note(const ImVec4& color, const std::string& text);  // wrapped, can be several lines
bool mainButton(const char* label);                       // what the card is for; full width
bool option(const char* label, bool* on);                 // a checkbox, smaller than ImGui's
std::string fit(const std::string& text, float width);    // cuts text that is too wide: "Some te..."
void copyableValue(const char* label, const std::string& value);

// A line in the list of computers: a little screen, the name, details below it, a word at the right.
bool computerRow(const std::string& id, const std::string& name, const std::string& details,
                 const char* tag, const ImVec4& color, bool selected);

// Files copied on the other computer. On macOS they are downloaded before they can be pasted, large
// ones only when asked to; elsewhere there is never anything to show.
bool worthShowing(const ClipFiles::Download& d);
struct CopiedText {
  std::string text, brief;       // brief: a word or two, next to the icon in the menu bar
  const char* start = nullptr;   // the button for CopiedClick::Download, if there is one
  const char* cancel = nullptr;  // the button for CopiedClick::Dismiss
};
CopiedText copiedText(const ClipFiles::Download& d);
enum class CopiedClick { None, Download, Dismiss };
CopiedClick copiedFiles(const ClipFiles::Download& d);

}  // namespace rd::ui
