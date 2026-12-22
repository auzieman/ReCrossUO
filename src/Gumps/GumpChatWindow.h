// SPDX-License-Identifier: AGPL-3.0-or-later

// Tabbed chat window (EC style): one scrollback for speech, party, guild,
// conference channel and system lines with a tab filter, and one input line
// that speaks on the selected tab's channel. Replaces the classic conference
// gump on the Chat button; the classic speech console keeps working beside it.

#pragma once

#include "Gump.h"

class CGumpChatWindow : public CGump
{
public:
    enum TAB
    {
        TAB_ALL = 0,
        TAB_SAY,
        TAB_PARTY,
        TAB_GUILD,
        TAB_CHANNEL,
        TAB_SYSTEM,
        TAB_COUNT
    };

    CGumpChatWindow(short x, short y, int tab = TAB_ALL);
    virtual ~CGumpChatWindow() override = default;

    int Tab = TAB_ALL;

    astr_t SaveFields() const;
    void LoadFields(const std::vector<astr_t> &fields, size_t first);

    void SelectTab(int tab);
    void FocusInput();
    static CGumpChatWindow *Find();
    // Enter on an empty game console moves typing into the chat window
    static bool TakeFocusFromConsole();

    virtual void PrepareContent() override;
    virtual void UpdateContent() override;
    virtual void OnLeftMouseButtonUp() override;
    virtual void OnMidMouseButtonScroll(bool up) override;
    virtual void OnTextInput(const TextEvent &ev) override;
    virtual void OnKeyDown(const KeyEvent &ev) override;
    GUMP_BUTTON_EVENT_H override;

private:
    class CGUITextEntry *m_Input = nullptr;
    wstr_t m_InputText;
    bool m_InputFocused = false;
    uint32_t m_Revision = 0;
    uint32_t m_ChannelRevision = 0;
    int m_Scroll = 0; // lines scrolled up from the newest

    bool InputFocused() const;
    void Send();
    bool Shows(uint8_t channel) const;
};
