// SPDX-License-Identifier: AGPL-3.0-or-later

// Chat log: the speech, party, guild, conference channel and system lines,
// each tagged with where it came from, for the tabbed chat window. Fed from
// the client's message creation (CreateTextMessage / CreateUnicodeTextMessage);
// the packet handlers that know better (party, guild, conference) route the
// next captured message to their channel with a clean speaker and text.

#pragma once

#include <deque>
#include <common/str.h>
#include <xuocore/enumlist.h>

enum CHAT_LOG_CHANNEL : uint8_t
{
    CLC_SAY = 0,
    CLC_PARTY,
    CLC_GUILD,
    CLC_CHANNEL,
    CLC_SYSTEM,
    CLC_COUNT,
    CLC_SKIP = 0xFF // routed away (item labels and the like)
};

struct ChatLogEntry
{
    uint8_t Channel = CLC_SYSTEM;
    uint16_t Hue = 0;
    astr_t Speaker;
    wstr_t Text;
};

class CChatLog
{
public:
    static constexpr size_t MAX_ENTRIES = 600;

    std::deque<ChatLogEntry> Entries;
    uint32_t Revision = 0;

    // the next Capture goes to channel, with speaker/text replacing what the
    // message creation passes (empty text keeps the captured one)
    void Route(uint8_t channel, const astr_t &speaker = {}, const wstr_t &text = {});
    void Capture(TEXT_TYPE type, uint32_t serial, uint16_t hue, const wstr_t &text);
    void Add(uint8_t channel, uint16_t hue, const astr_t &speaker, const wstr_t &text);
    void Clear();

private:
    bool m_Routed = false;
    uint8_t m_RouteChannel = CLC_SYSTEM;
    astr_t m_RouteSpeaker;
    wstr_t m_RouteText;
};

extern CChatLog g_ChatLog;
