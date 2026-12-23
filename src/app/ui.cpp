#include "app/ui.h"

#include <cstdio>
#include <filesystem>

#include "common/utf8.h"

namespace rd::ui {
namespace {

ImVec4 rgb(unsigned hex, float alpha = 1.0f) {
  return ImVec4(((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f, alpha);
}

void loadFont(float size) {
  ImGuiIO& io = ImGui::GetIO();
  const char* candidates[] = {
#ifdef _WIN32
      "C:\\Windows\\Fonts\\segoeui.ttf",
#elif defined(__APPLE__)
      "/System/Library/Fonts/SFNS.ttf",
      "/System/Library/Fonts/Supplemental/Arial.ttf",
#else
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
#endif
  };
  for (const char* path : candidates) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && io.Fonts->AddFontFromFileTTF(path, size)) return;
  }
  io.Fonts->AddFontDefault();  // ASCII only
}

void drawScreen(ImDrawList* draw, const ImVec2& c, float r, ImU32 color) {
  const float line = r * 0.2f;
  draw->AddRect(ImVec2(c.x - r, c.y - r * 0.8f), ImVec2(c.x + r, c.y + r * 0.5f), color, r * 0.25f, line);
  draw->AddLine(ImVec2(c.x, c.y + r * 0.5f), ImVec2(c.x, c.y + r * 0.9f), color, line);
  draw->AddLine(ImVec2(c.x - r * 0.5f, c.y + r * 0.9f), ImVec2(c.x + r * 0.5f, c.y + r * 0.9f), color, line);
}

std::string sizeText(uint64_t bytes) {
  char s[32];
  std::snprintf(s, sizeof s, bytes < 1'000'000'000 ? "%.1f MB" : "%.2f GB", bytes / (bytes < 1'000'000'000 ? 1e6 : 1e9));
  return s;
}

float progress(const ClipFiles::Download& d) {
  return d.total.bytes ? float(double(d.done) / double(d.total.bytes)) : 0;
}

}  // namespace

void setup(float scale) {
  ImGui::StyleColorsDark();
  ImGuiStyle& s = ImGui::GetStyle();
  s.WindowPadding = ImVec2(16, 14);
  s.FramePadding = ImVec2(10, 7);
  s.ItemSpacing = ImVec2(10, 9);
  s.ItemInnerSpacing = ImVec2(8, 6);
  s.ScrollbarSize = 12;
  s.WindowRounding = 0;
  s.ChildRounding = 8;
  s.FrameRounding = 6;
  s.GrabRounding = 6;
  s.WindowBorderSize = 0;
  s.ScaleAllSizes(scale);
  s.FontScaleDpi = scale;

  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = rgb(0xE9EBEF);
  c[ImGuiCol_WindowBg] = rgb(0x15171C);
  c[ImGuiCol_ChildBg] = rgb(0x1E2128);
  c[ImGuiCol_PopupBg] = rgb(0x262A33);
  c[ImGuiCol_Border] = rgb(0x2E323D);
  c[ImGuiCol_FrameBg] = rgb(0x2A2E38);
  c[ImGuiCol_FrameBgHovered] = rgb(0x333845);
  c[ImGuiCol_FrameBgActive] = rgb(0x3A4050);
  c[ImGuiCol_Button] = rgb(0x343A48);
  c[ImGuiCol_ButtonHovered] = rgb(0x414859);
  c[ImGuiCol_ButtonActive] = rgb(0x4B5367);
  c[ImGuiCol_CheckMark] = rgb(0x6FA0FF);
  c[ImGuiCol_ScrollbarBg] = rgb(0, 0);
  c[ImGuiCol_Header] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_HeaderActive] = rgb(0, 0);
  c[ImGuiCol_PlotHistogram] = rgb(0x3B73E8);  // progress bars
  loadFont(16.0f);
}

void beginCard(const char* title, const ImVec2& size, const std::string& status, const ImVec4& color) {
  ImGuiChildFlags flags = ImGuiChildFlags_Borders;
  if (size.y == 0) flags |= ImGuiChildFlags_AutoResizeY;
  ImGui::BeginChild(title, size, flags);
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.2f);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
  if (status.empty()) return;
  const float width = ImGui::CalcTextSize(status.c_str()).x;
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width);
  ImGui::TextColored(color, "%s", status.c_str());
}

void endCard() { ImGui::EndChild(); }

void caption(const char* text) {
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.875f);
  ImGui::TextColored(kDim, "%s", text);
  ImGui::PopFont();
}

void note(const ImVec4& color, const std::string& text) {
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextWrapped("%s", text.c_str());
  ImGui::PopStyleColor();
}

bool mainButton(const char* label) {
  ImGui::PushStyleColor(ImGuiCol_Button, rgb(0x3B73E8));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x4F85F5));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0x2F62CC));
  const bool clicked = ImGui::Button(label, ImVec2(-1, ImGui::GetFrameHeight() * 1.2f));
  ImGui::PopStyleColor(3);
  return clicked;
}

bool option(const char* label, bool* on) {
  const ImGuiStyle& style = ImGui::GetStyle();
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, style.FramePadding.y * 0.5f));
  const bool changed = ImGui::Checkbox(label, on);
  ImGui::PopStyleVar();
  return changed;
}

std::string fit(const std::string& text, float width) {
  if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
  size_t n = text.size();
  std::string cut;
  do cut = cutUtf8(text, --n) + "...";
  while (n > 0 && ImGui::CalcTextSize(cut.c_str()).x > width);
  return cut;
}

void copyableValue(const char* label, const std::string& value) {
  caption(label);
  const float top = ImGui::GetCursorPosY(), height = ImGui::GetFrameHeight();
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.5f);
  ImGui::SetCursorPosY(top + (height - ImGui::GetTextLineHeight()) / 2);
  ImGui::TextUnformatted(value.c_str());
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::SetCursorPosY(top);
  if (ImGui::Button(("Copy##" + std::string(label)).c_str())) ImGui::SetClipboardText(value.c_str());
}

bool computerRow(const std::string& id, const std::string& name, const std::string& details,
                 const char* tag, const ImVec4& color, bool selected) {
  const float em = ImGui::GetFontSize();
  const bool clicked = ImGui::Selectable(("##" + id).c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick,
                                         ImVec2(0, em * 2.9f));
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const float middle = (a.y + b.y) / 2, left = a.x + em * 3.0f, right = b.x - em * 0.8f;
  const float tagLeft = right - ImGui::CalcTextSize(tag).x, width = tagLeft - em * 0.8f - left;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  if (selected || ImGui::IsItemHovered())
    draw->AddRectFilled(a, b, ImGui::GetColorU32(rgb(0x3B73E8, selected ? 0.35f : 0.15f)), em * 0.4f);
  drawScreen(draw, ImVec2(a.x + em * 1.5f, middle), em * 0.65f, ImGui::GetColorU32(color));
  draw->AddText(ImVec2(tagLeft, middle - em * 0.5f), ImGui::GetColorU32(color), tag);
  const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
  if (details.empty()) {
    draw->AddText(ImVec2(left, middle - em * 0.5f), text, fit(name, width).c_str());
  } else {
    draw->AddText(ImVec2(left, middle - em * 1.1f), text, fit(name, width).c_str());
    draw->AddText(ImVec2(left, middle + em * 0.1f), ImGui::GetColorU32(kDim), fit(details, width).c_str());
  }
  return clicked;
}

bool worthShowing(const ClipFiles::Download& d) {
  using State = ClipFiles::Download::State;
  if (d.state == State::Running) return d.seconds > 0.4;  // small files are here before anyone looks
  if (d.state == State::Ready) return d.took > 0.4 && d.seconds < 5;
  return d.state != State::None;
}

CopiedText copiedText(const ClipFiles::Download& d) {
  using State = ClipFiles::Download::State;
  const std::string files = d.total.files == 1 ? "1 file" : std::to_string(d.total.files) + " files";
  const std::string all = files + ", " + sizeText(d.total.bytes);
  switch (d.state) {
    case State::None: break;
    case State::Waiting: return {"Copied on the other computer: " + all, "Download?", "Download", "Dismiss"};
    case State::Running:
      return {"Downloading " + files + ": " + sizeText(d.done) + " of " + sizeText(d.total.bytes),
              std::to_string(int(progress(d) * 100)) + "%", nullptr, "Cancel"};
    case State::Ready: return {all + ": ready to paste", "Ready to paste"};
    case State::Held:
      return {"Downloaded: " + all + ". Something else was copied meanwhile and is still on the clipboard.",
              "Downloaded", "Copy the files", "Dismiss"};
    case State::Failed: return {"Download failed: " + d.error, "Download failed", "Try again", "Dismiss"};
  }
  return {};
}

CopiedClick copiedFiles(const ClipFiles::Download& d) {
  using State = ClipFiles::Download::State;
  const CopiedText say = copiedText(d);
  ImGui::PushStyleColor(ImGuiCol_Text, d.state == State::Ready ? kGreen : d.state == State::Failed ? kRed
                                       : ImGui::GetStyleColorVec4(ImGuiCol_Text));
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 24);
  ImGui::TextUnformatted(say.text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  if (d.state == State::Running) ImGui::ProgressBar(progress(d), ImVec2(ImGui::GetFontSize() * 20, 0));
  CopiedClick click = CopiedClick::None;
  if (say.start && ImGui::Button(say.start)) click = CopiedClick::Download;
  if (say.start) ImGui::SameLine();
  if (say.cancel && ImGui::Button(say.cancel)) click = CopiedClick::Dismiss;
  return click;
}

}  // namespace rd::ui
