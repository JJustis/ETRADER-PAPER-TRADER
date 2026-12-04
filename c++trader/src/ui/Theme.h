#pragma once
#include "imgui.h"

// Same palette as COLORS in paperyahootraderfinal.py, so the C++ port
// reads as the same app rather than a generic ImGui demo window.
namespace Theme {
inline ImVec4 fromHex(unsigned r, unsigned g, unsigned b, float a = 1.0f) {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

inline const ImVec4 Bg        = fromHex(0x0f, 0x11, 0x15);
inline const ImVec4 BgAlt     = fromHex(0x16, 0x19, 0x23);
inline const ImVec4 Panel     = fromHex(0x1b, 0x1f, 0x2a);
inline const ImVec4 PanelAlt  = fromHex(0x22, 0x27, 0x35);
inline const ImVec4 Border    = fromHex(0x2a, 0x2f, 0x3d);
inline const ImVec4 Fg        = fromHex(0xe6, 0xe9, 0xef);
inline const ImVec4 FgDim     = fromHex(0x8b, 0x93, 0xa7);
inline const ImVec4 Accent    = fromHex(0x4f, 0x8c, 0xff);
inline const ImVec4 AccentAlt = fromHex(0x7a, 0xa2, 0xff);
inline const ImVec4 Up        = fromHex(0x26, 0xc2, 0x81);
inline const ImVec4 Down      = fromHex(0xff, 0x5c, 0x6c);
inline const ImVec4 Warn      = fromHex(0xff, 0xb4, 0x54);
inline const ImVec4 Buy       = Up;
inline const ImVec4 Sell      = Down;
inline const ImVec4 Grid      = fromHex(0x23, 0x28, 0x38);

inline ImVec4 lighten(ImVec4 c, float amt) {
    return ImVec4(c.x + (1 - c.x) * amt, c.y + (1 - c.y) * amt,
                  c.z + (1 - c.z) * amt, c.w);
}
inline ImVec4 darken(ImVec4 c, float amt) {
    return ImVec4(c.x * (1 - amt), c.y * (1 - amt), c.z * (1 - amt), c.w);
}

inline void apply() {
    ImGuiStyle& st = ImGui::GetStyle();
    ImVec4* colors = st.Colors;

    st.WindowRounding = 6.0f;
    st.ChildRounding = 6.0f;
    st.FrameRounding = 4.0f;
    st.PopupRounding = 6.0f;
    st.ScrollbarRounding = 6.0f;
    st.GrabRounding = 4.0f;
    st.TabRounding = 5.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.ItemSpacing = ImVec2(8, 6);
    st.FramePadding = ImVec2(8, 5);

    colors[ImGuiCol_Text]                 = Fg;
    colors[ImGuiCol_TextDisabled]          = FgDim;
    colors[ImGuiCol_WindowBg]              = Bg;
    colors[ImGuiCol_ChildBg]               = Panel;
    colors[ImGuiCol_PopupBg]               = Panel;
    colors[ImGuiCol_Border]                = Border;
    colors[ImGuiCol_FrameBg]               = PanelAlt;
    colors[ImGuiCol_FrameBgHovered]        = lighten(PanelAlt, 0.08f);
    colors[ImGuiCol_FrameBgActive]         = lighten(PanelAlt, 0.14f);
    colors[ImGuiCol_TitleBg]               = BgAlt;
    colors[ImGuiCol_TitleBgActive]         = BgAlt;
    colors[ImGuiCol_MenuBarBg]             = BgAlt;
    colors[ImGuiCol_ScrollbarBg]           = BgAlt;
    colors[ImGuiCol_ScrollbarGrab]         = PanelAlt;
    colors[ImGuiCol_ScrollbarGrabHovered]  = Accent;
    colors[ImGuiCol_ScrollbarGrabActive]   = AccentAlt;
    colors[ImGuiCol_CheckMark]             = Accent;
    colors[ImGuiCol_SliderGrab]            = Accent;
    colors[ImGuiCol_SliderGrabActive]      = AccentAlt;
    colors[ImGuiCol_Button]                = PanelAlt;
    colors[ImGuiCol_ButtonHovered]         = Accent;
    colors[ImGuiCol_ButtonActive]          = AccentAlt;
    colors[ImGuiCol_Header]                = PanelAlt;
    colors[ImGuiCol_HeaderHovered]         = darken(Accent, 0.2f);
    colors[ImGuiCol_HeaderActive]          = Accent;
    colors[ImGuiCol_Separator]             = Border;
    colors[ImGuiCol_SeparatorHovered]      = Accent;
    colors[ImGuiCol_SeparatorActive]       = AccentAlt;
    colors[ImGuiCol_ResizeGrip]            = PanelAlt;
    colors[ImGuiCol_ResizeGripHovered]     = Accent;
    colors[ImGuiCol_ResizeGripActive]      = AccentAlt;
    colors[ImGuiCol_Tab]                   = PanelAlt;
    colors[ImGuiCol_TabHovered]            = darken(Accent, 0.15f);
    colors[ImGuiCol_TabSelected]           = Accent;
    colors[ImGuiCol_TabDimmed]             = BgAlt;
    colors[ImGuiCol_TabDimmedSelected]     = PanelAlt;
    colors[ImGuiCol_PlotLines]             = Accent;
    colors[ImGuiCol_PlotHistogram]         = Accent;
    colors[ImGuiCol_TableHeaderBg]         = PanelAlt;
    colors[ImGuiCol_TableBorderStrong]     = Border;
    colors[ImGuiCol_TableBorderLight]      = Border;
    colors[ImGuiCol_TableRowBg]            = Panel;
    colors[ImGuiCol_TableRowBgAlt]         = lighten(Panel, 0.03f);
}

// Scoped colored-button helpers, mirroring the Python app's
// Buy.TButton / Sell.TButton / Danger.TButton / Accent.TButton styles.
inline bool buyButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, Buy);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, lighten(Buy, 0.15f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, darken(Buy, 0.1f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.04f, 0.1f, 0.07f, 1));
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}
inline bool sellButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, Sell);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, lighten(Sell, 0.15f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, darken(Sell, 0.1f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.1f, 0.04f, 0.05f, 1));
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}
inline bool dangerButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, Down);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, lighten(Down, 0.15f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, darken(Down, 0.1f));
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return clicked;
}
inline bool accentButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, Accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, AccentAlt);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, darken(Accent, 0.15f));
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return clicked;
}

// Hover tooltip for whatever widget was drawn immediately before this
// call — explains what the control does. ImGui's default hover delay
// and fade already give this a soft show/hide animation for free.
inline void hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
} // namespace Theme
