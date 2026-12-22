// SPDX-License-Identifier: AGPL-3.0-or-later

#include "ChatLog.h"
#include "Globals.h" // g_PlayerSerial
#include "GameObjects/GameWorld.h"
#include "GameObjects/GameObject.h"

CChatLog g_ChatLog;

void CChatLog::Route(uint8_t channel, const astr_t &speaker, const wstr_t &text)
{
    m_Routed = true;
    m_RouteChannel = channel;
    m_RouteSpeaker = speaker;
    m_RouteText = text;
}

void CChatLog::Capture(TEXT_TYPE type, uint32_t serial, uint16_t hue, const wstr_t &text)
{
    if (m_Routed)
    {
        m_Routed = false;
        if (m_RouteChannel != CLC_SKIP)
        {
            Add(m_RouteChannel, hue, m_RouteSpeaker, m_RouteText.empty() ? text : m_RouteText);
        }
        return;
    }

    switch (type)
    {
        case TT_SYSTEM:
            Add(CLC_SYSTEM, hue, {}, text);
            break;
        case TT_OBJECT:
        {
            astr_t speaker;
            if (g_World != nullptr)
            {
                if (CGameObject *obj = g_World->FindWorldObject(serial))
                {
                    // speech comes from mobiles; item text overhead stays out
                    if (!obj->NPC && serial != g_PlayerSerial)
                    {
                        return;
                    }
                    speaker = obj->GetName();
                }
            }
            Add(CLC_SAY, hue, speaker, text);
            break;
        }
        default: // client-side overhead text (TT_CLIENT) is not chat
            break;
    }
}

void CChatLog::Add(uint8_t channel, uint16_t hue, const astr_t &speaker, const wstr_t &text)
{
    if (text.empty() || channel >= CLC_COUNT)
    {
        return;
    }
    ChatLogEntry entry;
    entry.Channel = channel;
    entry.Hue = hue;
    entry.Speaker = speaker;
    entry.Text = text;
    Entries.push_back(entry);
    while (Entries.size() > MAX_ENTRIES)
    {
        Entries.pop_front();
    }
    Revision++;
}

void CChatLog::Clear()
{
    Entries.clear();
    m_Routed = false;
    Revision++;
}
