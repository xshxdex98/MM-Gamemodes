/*
    Open1560 - An Open Source Re-Implementation of Midtown Madness 1 Beta
    Copyright (C) 2020 Brick

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program. If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include "arts7/node.h"

#ifdef CreateFont
#    undef CreateFont
#endif

class agiBitmap;
class agiSurfaceDesc;

struct mmText
{
public:
    // ??0mmText@@QAE@XZ
    mmText() = default;

    // ??1mmText@@QAE@XZ
    ~mmText() = default;

    // ?Draw@mmText@@QAEXPAVagiSurfaceDesc@@MMPADPAX@Z | unused
    void Draw(agiSurfaceDesc* surface, f32 x, f32 y, char* text, void* font);

    // ?Draw2@mmText@@QAEXPAVagiSurfaceDesc@@MMPADPAXI@Z
    void Draw2(agiSurfaceDesc* surface, f32 x, f32 y, char* text, void* font, u32 color);

    // ?CreateFitBitmap@mmText@@SAPAVagiBitmap@@PADPAXHH@Z
    static RcOwner<agiBitmap> CreateFitBitmap(char* text, void* font, i32 color, i32 bg_color);

    // ?CreateFont@mmText@@SAPAXPADH@Z
    static void* CreateFont(const char* font_name, i32 height);

    // ?CreateLocFont@mmText@@SAPAXPAULocString@@H@Z
    static void* CreateLocFont(LocString* params, i32 screen_width);

    // ?DeleteFont@mmText@@SAXPAX@Z
    static void DeleteFont(void* font);

    // ?GetDC@mmText@@SAPAXPAVagiSurfaceDesc@@@Z
    static void* GetDC(agiSurfaceDesc* surface);

    // ?ReleaseDC@mmText@@SAXXZ
    static void ReleaseDC();

private:
    u8 byte0 {1};
    u8 byte1 {};
};

// check_size(mmText, 0x2);  // de-ossify pass: asm-free

#define MM_TEXT_VCENTER 0x1    // Centers text vertically
#define MM_TEXT_CENTER 0x2     // Centers text horizontally
#define MM_TEXT_BORDER 0x4     // Draw a white border
#define MM_TEXT_PADDING 0x10   // Shift text 2 pixels to the right
#define MM_TEXT_WORDBREAK 0x20 // Breaks lines which extend past the rectangle
#define MM_TEXT_REQUIRED 0x40  // Draw even if the text is empty
#define MM_TEXT_HIGHLIGHT 0x80 // Draws text using the highlight color (unimplemented)
#define MM_TEXT_RIGHT 0x100    // Aligns text to the right
#define MM_TEXT_BOTTOM 0x200   // Aligns text to the bottom

// MOD (NOT vanilla): draw a 1px OUTLINE around every glyph, by rendering the line eight times in
// kTextOutlineColor at one-pixel offsets before the real pass. Note this is a per-GLYPH outline and is a
// different thing entirely from MM_TEXT_BORDER above, which draws a box around the line's whole rectangle.
// Costs 9x the glyph rasterisation for that line, but a text node only re-renders when its content changes
// (mmTextNode::Cull gates on touched_), so it is paid per update and not per frame.
// Implemented in the FreeType backend, which is the one this project builds (see mmeffects/premake5.lua).
#define MM_TEXT_OUTLINE 0x400

// Shared text colors / sentinels — duplicated verbatim across both text backends
// (mmtext_win32.cpp, mmtext_freetype.cpp) and mmnumber.cpp; named once here to
// guard against copy-paste drift. RGB values (no alpha).
static constexpr u32 kTextWhite = 0xFFFFFF;    // default text / white border color
static constexpr u32 kHighlightColor = 0x00FFFF; // MM_TEXT_HIGHLIGHT color (yellow)
// MOD: MM_TEXT_OUTLINE glyph outline. Near-black rather than pure black ON PURPOSE — text nodes are created
// with BITMAP_TRANSPARENT (chroma key), and a pure-black outline risks being keyed out as transparent along
// with the cleared background. 0x010101 is indistinguishable to the eye and cannot collide with the key.
static constexpr u32 kTextOutlineColor = 0x010101;
static constexpr i32 kNoBgColor = -1;          // CreateFitBitmap "no background" sentinel

// Pipe-width breakpoint selecting HeightHigh vs HeightLow font sizes; shared by both
// text backends (mmtext_win32.cpp, mmtext_freetype.cpp CreateLocFont).
static constexpr i32 kPipeHiResWidth = 640;
// Both backends gate MM_TEXT_PADDING on the rect being wider than this many pixels.
static constexpr i32 kPaddingMinWidth = 4;

struct mmTextData
{
    u32 X {};
    u32 Y {};
    i32 Effects {}; // MM_TEXT_*
    void* Font {};
    char Text[256] {};
};

// check_size(mmTextData, 0x110);  // de-ossify pass: asm-free

class mmTextNode final : public asNode
{
public:
    // ??0mmTextNode@@QAE@XZ
    mmTextNode();

    // ??1mmTextNode@@UAE@XZ
    ~mmTextNode() override;

    // ?AddText@mmTextNode@@QAEHPAXPAULocString@@HMM@Z
    i32 AddText(void* font, LocString* text, i32 effects, f32 x, f32 y);

    // ?Cull@mmTextNode@@UAEXXZ
    void Cull() override;

    // ?GetFGColor@mmTextNode@@QAEIXZ
    u32 GetFGColor();

    // ?GetTextDimensions@mmTextNode@@QAEXPAXPAULocString@@AAM2@Z
    void GetTextDimensions(void* font, LocString* text, f32& width, f32& height);

    // ?Init@mmTextNode@@QAEXMMMMHH@Z
    void Init(f32 x, f32 y, f32 width, f32 height, i32 num_lines, i32 flags);

    // ?RenderText@mmTextNode@@QAEXPAVagiSurfaceDesc@@PAUmmTextData@@HI@Z
    void RenderText(agiSurfaceDesc* surface, mmTextData* lines, i32 num_lines, u32 enabled_lines);

    // ?SetEffects@mmTextNode@@QAEXHH@Z
    void SetEffects(i32 line, i32 effects);

    // ?SetFGColor@mmTextNode@@QAEXAAVVector4@@@Z
    void SetFGColor(Vector4& color);

    // ?SetPosition@mmTextNode@@QAEXHMM@Z
    void SetPosition(i32 line, f32 x, f32 y);

    // ?SetString@mmTextNode@@QAEXHPAULocString@@@Z
    void SetString(i32 line, LocString* text);

    // ?SetTextPosition@mmTextNode@@QAEXHMM@Z
    void SetTextPosition(i32 line, f32 x, f32 y);

    // ?Update@mmTextNode@@UAEXXZ
    void Update() override;

    agiBitmap* GetBitmap()
    {
        return text_bitmap_.get();
    }

    // mmHUD::PostChatMessage scrolls the chat backlog by reading/writing lines_ + touched_ directly.
    friend class mmHUD;

private:
    f32 x_ {};
    f32 y_ {};
    i32 line_count_ {};
    i32 max_lines_ {};
    u32 enabled_lines_ {0xFFFFFFFF};
    mmText int30_ {};
    Ptr<mmTextData[]> lines_;
    Rc<agiBitmap> text_bitmap_;
    u32 touched_ {1};
    u32 empty_ {};
    u32 format_ {};
    u32 fg_color_ {kTextWhite};
    u32 bg_color_ {};
};

// check_size(mmTextNode, 0x54);  // de-ossify pass: asm-free

struct mmLocFontInfo
{
    mmLocFontInfo(LocString* params);
    ~mmLocFontInfo();

    char* FontName;

    i32 HeightLow;  // Pipe < 640
    i32 HeightHigh; // Pipe >= 640

    i32 CharSet;
    i32 Weight;

private:
    char* Context;
};

// RGBA <-> BGRA
inline u32 TwiddleColor(u32 color)
{
    return ((color >> 16) & 0xFF) | (color & 0xFF00) | ((color & 0xFF) << 16);
}
