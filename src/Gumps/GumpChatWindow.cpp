// SPDX-License-Identifier: AGPL-3.0-or-later

#include "GumpChatWindow.h"
#include "../ChatLog.h"
#include "../CrossUO.h"
#include "../Globals.h"
#include "../SelectedObject.h"
#include "../PressedObject.h"
#include "../Managers/ChatManager.h"
#include "../Managers/ColorManager.h"
#include "../Managers/GumpManager.h"
#include "../Managers/ConfigManager.h"
#include "../Network/Packets.h"
#include "../TextEngine/GameConsole.h"
#include "xuocore/enumlist.h"

namespace
{
constexpr int WIDTH = 470;
constexpr int HEIGHT = 230;
constexpr int BORDER = 8;
constexpr int TAB_ROW = 20;
constexpr int INPUT_ROW = 22;

constexpr int ID_GCW_TAB = 10;     // + tab
constexpr int ID_GCW_CHANNEL = 50; // + channel index
constexpr int ID_GCW_INPUT = 5;

constexpr uint16_t TAB_HUE = 0x0481;
constexpr uint16_t TAB_ACTIVE_HUE = 0x0035;

const char *const TAB_NAMES[CGumpChatWindow::TAB_COUNT] = { "All",   "Say",     "Party",
                                                            "Guild", "Channel", "System" };
const char *const SEND_LABELS[CGumpChatWindow::TAB_COUNT] = { "Say:",   "Say:",  "Party:",
                                                              "Guild:", "Chan:", "Say:" };
const wchar_t *const ALL_TAGS[CLC_COUNT] = { L"", L"[Party] ", L"[Guild] ", L"[Chan] ", L"" };

// the hue as drawn on the dark chat background: hues whose bright end is
// still dark (notoriety blue, deep reds...) are replaced by the light default
uint16_t ReadableHue(uint16_t hue)
{
    constexpr uint16_t FALLBACK = 0x03B2;
    const int count = g_ColorManager.GetHuesCount();
    if (hue == 0 || count == 0 || (hue & 0x8000) != 0)
    {
        return FALLBACK;
    }
    int index = hue % count;
    if (index == 0)
    {
        index = 1;
    }
    const float *p = &g_ColorManager.m_HuesFloat[index - 1].Palette[0];
    const int bright = 31 * 3; // the brightest of the 32 shades
    const float luma = 0.299f * p[bright - 3] + 0.587f * p[bright - 2] + 0.114f * p[bright - 1];
    return luma < 0.45f ? FALLBACK : hue;
}
} // namespace

CGumpChatWindow::CGumpChatWindow(short x, short y, int tab)
    : CGump(GT_CHAT_WINDOW, 0, x, y)
    , Tab(tab >= 0 && tab < TAB_COUNT ? tab : TAB_ALL)
{
    WantUpdateContent = true;
}

astr_t CGumpChatWindow::SaveFields() const
{
    return str_from(Tab);
}

void CGumpChatWindow::LoadFields(const std::vector<astr_t> &fields, size_t first)
{
    if (first < fields.size())
    {
        const int tab = str_to_int(fields[first]);
        Tab = (tab >= 0 && tab < TAB_COUNT) ? tab : TAB_ALL;
    }
    WantUpdateContent = true;
}

CGumpChatWindow *CGumpChatWindow::Find()
{
    return (CGumpChatWindow *)g_GumpManager.GetGump(0, 0, GT_CHAT_WINDOW);
}

bool CGumpChatWindow::TakeFocusFromConsole()
{
    CGumpChatWindow *window = Find();
    if (window == nullptr || g_EntryPointer != &g_GameConsole || g_GameConsole.Length() != 0 ||
        g_ConsolePrompt != 0u)
    {
        return false;
    }
    window->FocusInput();
    return true;
}

void CGumpChatWindow::SelectTab(int tab)
{
    if (tab < 0 || tab >= TAB_COUNT)
    {
        return;
    }
    Tab = tab;
    m_Scroll = 0;
    WantUpdateContent = true;
}

void CGumpChatWindow::FocusInput()
{
    if (m_Input != nullptr)
    {
        g_EntryPointer = &m_Input->m_Entry;
        m_InputFocused = true;
        WantRedraw = true;
    }
}

bool CGumpChatWindow::InputFocused() const
{
    return m_Input != nullptr && g_EntryPointer == &m_Input->m_Entry;
}

bool CGumpChatWindow::Shows(uint8_t channel) const
{
    switch (Tab)
    {
        case TAB_SAY:
            return channel == CLC_SAY;
        case TAB_PARTY:
            return channel == CLC_PARTY;
        case TAB_GUILD:
            return channel == CLC_GUILD;
        case TAB_CHANNEL:
            return channel == CLC_CHANNEL;
        case TAB_SYSTEM:
            return channel == CLC_SYSTEM;
        default:
            return true;
    }
}

void CGumpChatWindow::PrepareContent()
{
    if (m_Revision != g_ChatLog.Revision)
    {
        m_Revision = g_ChatLog.Revision;
        WantUpdateContent = true;
    }
    const uint32_t channelRevision = (uint32_t)g_ChatManager.Channels.size() * 31u +
                                     (uint32_t)g_ChatManager.CurrentChannelName.size();
    if (Tab == TAB_CHANNEL && channelRevision != m_ChannelRevision)
    {
        m_ChannelRevision = channelRevision;
        WantUpdateContent = true;
    }
}

void CGumpChatWindow::UpdateContent()
{
    // the rebuild destroys the entry: keep what was typed and the focus
    if (m_Input != nullptr)
    {
        m_InputText = m_Input->m_Entry.GetTextW();
        m_InputFocused = InputFocused();
        if (m_InputFocused)
        {
            g_EntryPointer = nullptr;
        }
    }
    m_Input = nullptr;
    Clear();

    Add(new CGUIResizepic(0, 0x0A3C, 0, 0, WIDTH, HEIGHT));
    Add(new CGUIAlphaBlending(true, 0.75f));
    Add(new CGUIColoredPolygone(
        0, 0, BORDER, BORDER + TAB_ROW, WIDTH - BORDER * 2, HEIGHT - BORDER * 2 - TAB_ROW,
        0xFF0C0C0C));
    Add(new CGUIAlphaBlending(false, 1.0f));

    // tabs
    int tx = BORDER + 4;
    for (int i = 0; i < TAB_COUNT; i++)
    {
        auto *text = (CGUIText *)Add(new CGUIText(i == Tab ? TAB_ACTIVE_HUE : TAB_HUE, tx, BORDER + 2));
        text->CreateTextureA(1, TAB_NAMES[i]);
        const int w = text->m_Texture.Width;
        if (i == Tab)
        {
            Add(new CGUIColoredPolygone(0, 0, tx, BORDER + TAB_ROW - 3, w, 2, 0xFF3AB0E8));
        }
        Add(new CGUIHitBox(ID_GCW_TAB + i, tx - 4, BORDER, w + 8, TAB_ROW, true));
        tx += w + 16;
    }

    int top = BORDER + TAB_ROW + 2;

    // the conference channels: click to join, the current one highlighted
    if (Tab == TAB_CHANNEL)
    {
        int cx = BORDER + 4;
        const auto &channels = g_ChatManager.Channels;
        if (channels.empty())
        {
            auto *text = (CGUIText *)Add(new CGUIText(0x03B2, cx, top));
            text->CreateTextureA(1, "No chat channels from the server yet");
        }
        for (int i = 0; i < (int)channels.size() && i < 12; i++)
        {
            const bool current = channels[i].Name == g_ChatManager.CurrentChannelName;
            auto *text = (CGUIText *)Add(new CGUIText(current ? TAB_ACTIVE_HUE : 0x0044, cx, top));
            text->CreateTextureA(1, current ? "[" + channels[i].Name + "]" : channels[i].Name);
            const int w = text->m_Texture.Width;
            Add(new CGUIHitBox(ID_GCW_CHANNEL + i, cx - 2, top, w + 4, 16, true));
            cx += w + 12;
            if (cx > WIDTH - 60)
            {
                break;
            }
        }
        top += 18;
    }

    // scrollback, newest at the bottom
    const int bottom = HEIGHT - BORDER - INPUT_ROW - 2;
    const int textWidth = WIDTH - BORDER * 2 - 10;
    int y = bottom;
    int skipped = 0;
    for (auto it = g_ChatLog.Entries.rbegin(); it != g_ChatLog.Entries.rend(); ++it)
    {
        if (!Shows(it->Channel))
        {
            continue;
        }
        if (skipped < m_Scroll)
        {
            skipped++;
            continue;
        }
        wstr_t line;
        if (Tab == TAB_ALL)
        {
            line = ALL_TAGS[it->Channel];
        }
        if (!it->Speaker.empty())
        {
            line += wstr_from(it->Speaker) + L": ";
        }
        line += it->Text;
        auto *text = new CGUIText(ReadableHue(it->Hue), BORDER + 5, 0);
        text->CreateTextureW(0, line, 30, textWidth);
        const int h = text->m_Texture.Height;
        if (y - h < top)
        {
            delete text;
            break;
        }
        y -= h;
        text->SetY(y);
        Add(text);
    }
    if (m_Scroll > 0)
    {
        auto *more = (CGUIText *)Add(new CGUIText(TAB_ACTIVE_HUE, WIDTH - BORDER - 70, bottom - 14));
        more->CreateTextureA(9, "scrolled up");
    }

    // input line
    const int iy = HEIGHT - BORDER - INPUT_ROW + 3;
    Add(new CGUIColoredPolygone(
        0, 0, BORDER + 2, iy - 2, WIDTH - BORDER * 2 - 4, INPUT_ROW - 2, 0xFF22201A));
    auto *label = (CGUIText *)Add(new CGUIText(TAB_ACTIVE_HUE, BORDER + 6, iy));
    label->CreateTextureA(1, SEND_LABELS[Tab]);
    const int ex = BORDER + 10 + label->m_Texture.Width;
    Add(new CGUIHitBox(ID_GCW_INPUT, ex, iy - 2, WIDTH - BORDER - 6 - ex, INPUT_ROW - 2));
    m_Input = (CGUITextEntry *)Add(new CGUITextEntry(
        ID_GCW_INPUT, 0x0481, 0x0481, 0x0481, ex, iy, WIDTH - BORDER - 10 - ex, true, 0));
    m_Input->m_Entry.SetTextW(m_InputText);
    if (m_InputFocused)
    {
        g_EntryPointer = &m_Input->m_Entry;
    }
}

void CGumpChatWindow::Send()
{
    if (m_Input == nullptr)
    {
        return;
    }
    wstr_t text = m_Input->m_Entry.GetTextW();
    while (!text.empty() && text.front() == L' ')
    {
        text.erase(0, 1);
    }
    m_Input->m_Entry.SetTextW({});
    m_InputText.clear();
    m_Scroll = 0;
    // EC style: sending hands the keyboard back to the game (hotbar keys,
    // walking); Enter on an empty console comes back here
    g_EntryPointer = &g_GameConsole;
    m_InputFocused = false;
    WantRedraw = true;
    if (text.empty())
    {
        return;
    }

    // commands and explicit prefixes always go through the console parser
    const wchar_t first = text[0];
    const bool explicitPrefix = first == L'.' || first == L'[' || first == L'/' || first == L'\\' ||
                                first == L'|' || first == L'!' || first == L';' || first == L':';
    switch (explicitPrefix ? TAB_SAY : Tab)
    {
        case TAB_PARTY:
            // the Tabor shard's party (the llama companions) listens to speech
            // starting with '=' (taborparty.js onTalk); its companions only sit
            // in a virtual party, so UO party chat ('/') never reaches them.
            // Typing '/' yourself still sends real party chat (explicit prefix)
            SendConsoleText(L"=" + text);
            break;
        case TAB_GUILD:
            SendConsoleText(L"\\" + text);
            break;
        case TAB_CHANNEL:
            if (g_ChatManager.CurrentChannelName.empty())
            {
                g_ChatLog.Add(CLC_SYSTEM, 0x0026, {}, L"Join a channel first (click one above)");
                break;
            }
            CPacketChatMessage(text).Send();
            break;
        default:
            SendConsoleText(text);
            break;
    }
}

void CGumpChatWindow::OnLeftMouseButtonUp()
{
    CGump::OnLeftMouseButtonUp(); // tabs/channels -> OnButton, entry click focuses
    if (g_PressedObject.LeftGump == this && g_PressedObject.LeftSerial == ID_GCW_INPUT)
    {
        FocusInput();
    }
}

void CGumpChatWindow::OnMidMouseButtonScroll(bool up)
{
    const int before = m_Scroll;
    m_Scroll += up ? 3 : -3;
    if (m_Scroll < 0)
    {
        m_Scroll = 0;
    }
    if ((int)g_ChatLog.Entries.size() > 0 && m_Scroll > (int)g_ChatLog.Entries.size() - 1)
    {
        m_Scroll = (int)g_ChatLog.Entries.size() - 1;
    }
    if (m_Scroll != before)
    {
        WantUpdateContent = true;
    }
}

void CGumpChatWindow::OnTextInput(const TextEvent &ev)
{
    if (!InputFocused())
    {
        return;
    }
    const auto ch = EvChar(ev);
    if (ch != '\0' && ch != '\n' && ch != '\r')
    {
        g_EntryPointer->Insert(ch);
        WantRedraw = true;
    }
}

void CGumpChatWindow::OnKeyDown(const KeyEvent &ev)
{
    if (!InputFocused())
    {
        return;
    }
    const auto key = EvKey(ev);
    switch (key)
    {
        case KEY_RETURN:
        case KEY_RETURN2:
            Send();
            break;
        case KEY_ESCAPE:
            // back to the game: the classic console owns the keyboard again
            g_EntryPointer = &g_GameConsole;
            WantRedraw = true;
            break;
        case KEY_TAB:
            SelectTab((Tab + 1) % TAB_COUNT);
            break;
        case KEY_HOME:
        case KEY_END:
        case KEY_LEFT:
        case KEY_RIGHT:
        case KEY_DELETE:
        case KEY_BACK:
            g_EntryPointer->OnKey(this, key);
            WantRedraw = true;
            break;
        default:
            break;
    }
}

void CGumpChatWindow::GUMP_BUTTON_EVENT_C
{
    if (serial >= ID_GCW_TAB && serial < ID_GCW_TAB + TAB_COUNT)
    {
        SelectTab(serial - ID_GCW_TAB);
        return;
    }
    const int channel = serial - ID_GCW_CHANNEL;
    const auto &channels = g_ChatManager.Channels;
    if (channel >= 0 && channel < (int)channels.size())
    {
        CPacketChatJoin(wstr_from(channels[channel].Name)).Send();
    }
}
