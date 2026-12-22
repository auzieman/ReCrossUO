// SPDX-License-Identifier: AGPL-3.0-or-later

#include "GumpHotbar.h"
#include "GumpAbility.h"
#include "GumpSkill.h"
#include "GumpSpell.h"
#include "../CrossUO.h"
#include "../Globals.h" // g_Ticks, g_Ability, g_Language
#include "../Spells.h"
#include "../ToolTip.h"
#include "../PressedObject.h"
#include "../SelectedObject.h"
#include "../GameObjects/GameItem.h"
#include "../GameObjects/GamePlayer.h"
#include "../GameObjects/GameWorld.h"
#include "../GameObjects/GameCharacter.h"
#include "../GameObjects/ObjectOnCursor.h"
#include "../Managers/ClilocManager.h"
#include "../Managers/FontsManager.h"
#include "../Utility/TextFileWriter.h" // TextSplit, TextToUInt
#include "../Managers/GumpManager.h"
#include "../Managers/MouseManager.h"
#include "../Managers/SkillsManager.h"
#include "../Platform.h" // SDL key names
#include "../TextEngine/GameConsole.h" // SendConsoleText
#include "../Macro.h"    // s_MacroActionName, s_MacroAction
#include "../TargetGump.h" // g_NewTargetSystem
#include "../Managers/MacroManager.h"
#include "xuocore/enumlist.h"
#if defined(XUO_ASSISTANT)
#include <config/assistantconfig.h> // xuoassist::g_AssistantConfig (macros, dress sets)
#include <core/dressagent.h>        // xuoassist::g_DressAgent
#include <macros/macroexecutor.h>   // xuoassist::g_MacroExecutor
#include <ui/tabmacros.h>           // xuoassist::TabMacros_NewMacroFocused
#include "../Assistant/AssistantWindow.h"
#endif

namespace
{
constexpr int SLOT_SIZE = 44;
constexpr int SLOT_GAP = 4;
constexpr int BORDER = 8;
constexpr int BAR_HEIGHT = BORDER * 2 + SLOT_SIZE;
constexpr int PICKER_ROW = 18;
constexpr int PICKER_WIDTH = 260;

constexpr int ID_GHB_SLOT = 100;    // + slot index
constexpr int ID_GHB_PICKER = 1000; // + picker entry index
constexpr int ID_GHB_ICON = 2000;   // + icon choice index on the page
constexpr int ID_GHB_ICON_PREV = 1990;
constexpr int ID_GHB_ICON_NEXT = 1991;
constexpr int ID_GHB_ICON_CANCEL = 1992;
constexpr int ICON_COLUMNS = 8;
constexpr int ICON_ROWS = 4;

constexpr uint16_t ACTIVE_HUE = 38;
constexpr uint16_t LABEL_HUE = 0x0481;
constexpr uint16_t COUNT_HUE = 0x0035;

enum PICKER_ACTION
{
    PA_ASSIGN = 0,
    PA_CLEAR,
    PA_ADD_SLOT,
    PA_REMOVE_SLOT,
    PA_NEW_BAR,
    PA_CLOSE_BAR,
    PA_SAVE_GEAR,
    PA_TOGGLE_DISARM,
    PA_NEW_MACRO,
    PA_CHOOSE_ICON,
    PA_RESET_ICON,
    PA_SET_KEY,
    PA_CLEAR_KEY,
    PA_COMBAT_PRESET,
    PA_DECOR_BAR,
};

struct ActionInfo
{
    const char *Label;  // slot label
    const char *Name;   // picker / tooltip text
    const wchar_t *Say; // spoken instead of a macro action (house commands)
    MACRO_CODE Code;    // the client macro action it runs (MC_NONE = custom)
    MACRO_SUB_CODE Sub; // its sub action
    uint16_t Art;       // item art shown in the slot, 0 = label only
};

const ActionInfo ACTIONS[HA_COUNT] = {
    { "", "", nullptr, MC_NONE, MSC_NONE, 0 },
    { "Atk Near", "Attack nearest monster", nullptr, MC_NONE, MSC_NONE, 0 },
    { "Atk Last", "Attack last target", nullptr, MC_ATTACK_LAST, MSC_NONE, 0 },
    { "Heal", "Bandage self", nullptr, MC_BANDAGE_SELF, MSC_NONE, 0x0E21 },
    { "Heal Tgt", "Bandage selected target", nullptr, MC_BANDAGE_TARGET, MSC_NONE, 0x0E21 },
    { "War", "War / peace", nullptr, MC_WAR_PEACE, MSC_NONE, 0 },
    { "L.Spell", "Last spell", nullptr, MC_LAST_SPELL, MSC_NONE, 0 },
    { "L.Skill", "Last skill", nullptr, MC_LAST_SKILL, MSC_NONE, 0 },
    { "L.Obj", "Last object", nullptr, MC_LAST_OBJECT, MSC_NONE, 0 },
    { "Names", "All names", nullptr, MC_ALL_NAMES, MSC_NONE, 0 },
    { "Sel Near", "Select nearest enemy", nullptr, MC_SELECT_NEAREST, MSC_G7_HOSTILE, 0 },
    { "Lock", "Lock down (house)", L"I wish to lock this down", MC_NONE, MSC_NONE, 0 },
    { "Release", "Release (house)", L"I wish to release this", MC_NONE, MSC_NONE, 0 },
    { "Secure", "Secure container (house)", L"I wish to secure this", MC_NONE, MSC_NONE, 0 },
    { "Unsecure", "Unsecure container (house)", L"I wish to unsecure this", MC_NONE, MSC_NONE, 0 },
};

void HotbarMessage(const astr_t &text);

void RunClientAction(MACRO_CODE code, MACRO_SUB_CODE sub)
{
    g_MacroManager.ExecuteFromLists(
        { s_MacroActionName[code] }, { sub != MSC_NONE ? s_MacroAction[sub] : "" });
}

void AttackNearest()
{
    // "nearest monster": living, non-human creatures that are not invulnerable
    // and not our own renamable pets; anything flagged attackable (grey,
    // criminal, enemy, murderer) wins over a blue creature at the same range
    if (g_World == nullptr || g_Player == nullptr)
    {
        return;
    }
    constexpr int RANGE = 12;
    CGameCharacter *best = nullptr;
    int bestScore = 0;
    for (auto *obj = (CGameObject *)g_World->m_Items; obj != nullptr;
         obj = (CGameObject *)obj->m_Next)
    {
        if (!obj->NPC || obj->Serial == g_PlayerSerial || obj->IsHuman())
        {
            continue;
        }
        auto *mob = (CGameCharacter *)obj;
        if (mob->IsDead() || mob->Notoriety == NT_INVULNERABLE)
        {
            continue;
        }
        const int distance = GetDistance(g_Player, obj);
        if (distance > RANGE)
        {
            continue;
        }
        // attackable flags first, then everything else; renamable creatures
        // (our pets - though a GM may rename anything) only as a last resort
        const bool flagged = mob->Notoriety >= NT_SOMEONE_GRAY && mob->Notoriety <= NT_MURDERER;
        const int score =
            distance + (flagged ? 0 : RANGE + 1) + (mob->CanChangeName ? 2 * (RANGE + 1) : 0);
        if (best == nullptr || score < bestScore)
        {
            best = mob;
            bestScore = score;
        }
    }
    if (best == nullptr)
    {
        HotbarMessage("Hotbar: no monster in range");
        return;
    }
    g_NewTargetSystem.Serial = best->Serial; // the target gump follows it
    g_Game.Attack(best->Serial);
    HotbarMessage("Attacking " + (best->GetName().empty() ? astr_t("target") : best->GetName()));
}

// the slot waiting for its key binding (bar serial + slot index)
uint32_t s_BindBar = 0;
int s_BindSlot = -1;

// gump art offered by "Choose icon": the spell school and ability icon
// ranges of the classic gump file (missing entries are filtered out)
const std::pair<uint16_t, uint16_t> ICON_RANGES[] = {
    { 0x08C0, 0x08FF }, // magery
    { 0x5000, 0x5010 }, // necromancy
    { 0x5100, 0x5109 }, // chivalry
    { 0x5200, 0x5220 }, // weapon abilities
    { 0x5300, 0x5307 }, // ninjitsu
    { 0x5400, 0x5405 }, // bushido
    { 0x59D8, 0x59E7 }, // spellweaving
    { 0x5DC0, 0x5DCF }, // mysticism
};

astr_t KeyText(const HotbarSlot &slot)
{
    if (slot.Key == 0)
    {
        return {};
    }
    astr_t text;
    if ((slot.Mods & HOTBAR_MOD_CTRL) != 0)
    {
        text += "C+";
    }
    if ((slot.Mods & HOTBAR_MOD_ALT) != 0)
    {
        text += "A+";
    }
    if ((slot.Mods & HOTBAR_MOD_SHIFT) != 0)
    {
        text += "S+";
    }
    const char *name = SDL_GetKeyName((SDL_Keycode)slot.Key);
    text += (name != nullptr && name[0] != 0) ? name : "?";
    return text;
}

// the weapon/shield serials an Arm/Disarm or disarm-to-cast took off,
// shared by every bar so any Arm slot puts them back
uint32_t s_HandSerials[2] = { 0, 0 };

std::vector<std::pair<int, uint32_t>> GearPairs(const astr_t &text)
{
    std::vector<std::pair<int, uint32_t>> out;
    for (const auto &pair : TextSplit(text, ';'))
    {
        const size_t dot = pair.find('.');
        if (dot == astr_t::npos)
        {
            continue;
        }
        const int layer = str_to_int(pair.substr(0, dot));
        if (layer > 0 && layer < 25)
        {
            out.emplace_back(layer, TextToUInt(pair.substr(dot + 1)));
        }
    }
    return out;
}

void HotbarMessage(const astr_t &text)
{
    g_Game.CreateTextMessage(TT_SYSTEM, 0, 3, 0x0035, text);
}

bool HandsFull()
{
    return g_Player != nullptr &&
           (g_Player->FindLayer(OL_1_HAND) != nullptr || g_Player->FindLayer(OL_2_HAND) != nullptr);
}

void RememberHands()
{
    for (int i = 0; i < 2; i++)
    {
        CGameItem *item = g_Player->FindLayer(OL_1_HAND + i);
        s_HandSerials[i] = item != nullptr ? item->Serial : 0;
    }
}

astr_t HexEncode(const astr_t &text)
{
    static const char digits[] = "0123456789abcdef";
    astr_t out;
    out.reserve(text.size() * 2);
    for (unsigned char c : text)
    {
        out += digits[c >> 4];
        out += digits[c & 0x0F];
    }
    return out;
}

astr_t HexDecode(const astr_t &text)
{
    auto nibble = [](char c) -> int
    {
        if (c >= '0' && c <= '9')
        {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f')
        {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F')
        {
            return c - 'A' + 10;
        }
        return -1;
    };
    astr_t out;
    for (size_t i = 0; i + 1 < text.size(); i += 2)
    {
        const int hi = nibble(text[i]);
        const int lo = nibble(text[i + 1]);
        if (hi < 0 || lo < 0)
        {
            break;
        }
        out += (char)((hi << 4) | lo);
    }
    return out;
}

bool ItemMatches(const CGameItem *item, uint16_t graphic, uint16_t hue)
{
    return item->Graphic == graphic && (hue == 0 || item->Color == hue);
}

// depth-first through the player's containers; equipped items are only
// considered at the top level (the paperdoll layers), never the bank
CGameItem *FindItem(CGameObject *container, uint16_t graphic, uint16_t hue, int depth = 0)
{
    if (container == nullptr || depth > 4)
    {
        return nullptr;
    }
    for (auto *item = (CGameItem *)container->m_Items; item != nullptr;
         item = (CGameItem *)item->m_Next)
    {
        if (item->Layer == OL_BANK)
        {
            continue;
        }
        if (ItemMatches(item, graphic, hue))
        {
            return item;
        }
    }
    for (auto *item = (CGameItem *)container->m_Items; item != nullptr;
         item = (CGameItem *)item->m_Next)
    {
        if (item->Layer == OL_BANK || item->m_Items == nullptr)
        {
            continue;
        }
        if (CGameItem *found = FindItem(item, graphic, hue, depth + 1))
        {
            return found;
        }
    }
    return nullptr;
}

uint32_t CountItems(CGameObject *container, uint16_t graphic, uint16_t hue, int depth = 0)
{
    if (container == nullptr || depth > 4)
    {
        return 0;
    }
    uint32_t count = 0;
    for (auto *item = (CGameItem *)container->m_Items; item != nullptr;
         item = (CGameItem *)item->m_Next)
    {
        if (item->Layer == OL_BANK)
        {
            continue;
        }
        if (ItemMatches(item, graphic, hue))
        {
            count += item->Count > 0 ? item->Count : 1;
        }
        if (item->m_Items != nullptr)
        {
            count += CountItems(item, graphic, hue, depth + 1);
        }
    }
    return count;
}

const Spell *SlotSpell(const HotbarSlot &slot)
{
    return GetSpellByGraphicAndType(slot.A, (SPELLBOOK_TYPE)(slot.B & 0xFF));
}

uint16_t AbilityGraphic(int index)
{
    return (uint16_t)(0x5200 + (g_Ability[index & 1] & 0x7F) - 1);
}
} // namespace

astr_t HotbarSlot::Encode() const
{
    return str_from((int)Kind) + ":" + str_from((int)A) + ":" + str_from((int)B) + ":" +
           HexEncode(Name) + ":" + str_from((int)Icon) + ":" + std::to_string(Key) + ":" +
           str_from((int)Mods);
}

HotbarSlot HotbarSlot::Decode(const astr_t &text)
{
    HotbarSlot slot;
    std::vector<astr_t> parts;
    size_t start = 0;
    while (true)
    {
        const size_t pos = text.find(':', start);
        parts.push_back(text.substr(start, pos == astr_t::npos ? astr_t::npos : pos - start));
        if (pos == astr_t::npos)
        {
            break;
        }
        start = pos + 1;
    }
    if (parts.size() < 3)
    {
        return slot;
    }
    const int kind = str_to_int(parts[0]);
    if (kind < HSK_EMPTY || kind >= HSK_COUNT)
    {
        return slot;
    }
    slot.Kind = (uint8_t)kind;
    slot.A = (uint16_t)str_to_int(parts[1]);
    slot.B = (uint16_t)str_to_int(parts[2]);
    if (parts.size() >= 4)
    {
        slot.Name = HexDecode(parts[3]);
    }
    if (parts.size() >= 7)
    {
        slot.Icon = (uint16_t)str_to_int(parts[4]);
        slot.Key = TextToUInt(parts[5]);
        slot.Mods = (uint8_t)str_to_int(parts[6]);
    }
    return slot;
}

CGumpHotbar::CGumpHotbar(uint32_t serial, short x, short y, int slotCount)
    : CGump(GT_HOTBAR, serial, x, y)
{
    if (slotCount < MIN_SLOTS)
    {
        slotCount = MIN_SLOTS;
    }
    else if (slotCount > MAX_SLOTS)
    {
        slotCount = MAX_SLOTS;
    }
    Slots.resize(slotCount);
    WantUpdateContent = true;
}

astr_t CGumpHotbar::SaveFields() const
{
    astr_t out = str_from((int)Serial) + "," + str_from((int)Slots.size());
    for (const auto &slot : Slots)
    {
        out += "," + slot.Encode();
    }
    return out;
}

void CGumpHotbar::LoadFields(const std::vector<astr_t> &fields, size_t first)
{
    if (first + 1 >= fields.size())
    {
        return;
    }
    int count = str_to_int(fields[first + 1]);
    if (count < MIN_SLOTS || count > MAX_SLOTS)
    {
        count = DEFAULT_SLOTS;
    }
    Slots.assign(count, HotbarSlot());
    for (int i = 0; i < count && first + 2 + i < fields.size(); i++)
    {
        Slots[i] = HotbarSlot::Decode(fields[first + 2 + i]);
    }
    WantUpdateContent = true;
}

int CGumpHotbar::BarWidth() const
{
    const int n = (int)Slots.size();
    return BORDER * 2 + n * SLOT_SIZE + (n - 1) * SLOT_GAP;
}

int CGumpHotbar::SlotX(int index) const
{
    return BORDER + index * (SLOT_SIZE + SLOT_GAP);
}

int CGumpHotbar::SlotAt(int x, int y) const
{
    const int lx = x - m_X;
    const int ly = y - m_Y;
    if (ly < BORDER || ly >= BORDER + SLOT_SIZE)
    {
        return -1;
    }
    for (int i = 0; i < (int)Slots.size(); i++)
    {
        const int sx = SlotX(i);
        if (lx >= sx && lx < sx + SLOT_SIZE)
        {
            return i;
        }
    }
    return -1;
}

CGumpHotbar *CGumpHotbar::FindAt(int x, int y)
{
    for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
         gump = (CGump *)gump->m_Next)
    {
        if (gump->GumpType == GT_HOTBAR && !gump->RemoveMark &&
            ((CGumpHotbar *)gump)->SlotAt(x, y) >= 0)
        {
            return (CGumpHotbar *)gump;
        }
    }
    return nullptr;
}

uint32_t CGumpHotbar::NextFreeSerial()
{
    uint32_t serial = 1;
    bool used = true;
    while (used)
    {
        used = false;
        for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
             gump = (CGump *)gump->m_Next)
        {
            if (gump->GumpType == GT_HOTBAR && gump->Serial == serial)
            {
                used = true;
                serial++;
                break;
            }
        }
    }
    return serial;
}

bool CGumpHotbar::HandleKey(uint32_t key, bool alt, bool ctrl, bool shift, bool repeat)
{
    if (key == SDLK_LCTRL || key == SDLK_RCTRL || key == SDLK_LALT || key == SDLK_RALT ||
        key == SDLK_LSHIFT || key == SDLK_RSHIFT || key == SDLK_LGUI || key == SDLK_RGUI)
    {
        return false;
    }
    const uint8_t mods = (alt ? HOTBAR_MOD_ALT : 0) | (ctrl ? HOTBAR_MOD_CTRL : 0) |
                         (shift ? HOTBAR_MOD_SHIFT : 0);

    if (s_BindSlot >= 0)
    {
        CGumpHotbar *target = nullptr;
        for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
             gump = (CGump *)gump->m_Next)
        {
            if (gump->GumpType == GT_HOTBAR && gump->Serial == s_BindBar)
            {
                target = (CGumpHotbar *)gump;
            }
        }
        const int slotIndex = s_BindSlot;
        s_BindSlot = -1;
        if (target == nullptr || slotIndex >= (int)target->Slots.size() || repeat)
        {
            return true;
        }
        if (key == SDLK_ESCAPE)
        {
            HotbarMessage("Hotbar: key binding cancelled");
            return true;
        }
        if (key == SDLK_BACKSPACE || key == SDLK_DELETE)
        {
            target->Slots[slotIndex].Key = 0;
            target->Slots[slotIndex].Mods = 0;
            target->WantUpdateContent = true;
            HotbarMessage("Hotbar: key binding cleared");
            return true;
        }
        // one binding per key: take it away from any other slot first
        for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
             gump = (CGump *)gump->m_Next)
        {
            if (gump->GumpType != GT_HOTBAR)
            {
                continue;
            }
            for (auto &other : ((CGumpHotbar *)gump)->Slots)
            {
                if (other.Key == key && other.Mods == mods)
                {
                    other.Key = 0;
                    other.Mods = 0;
                    gump->WantUpdateContent = true;
                }
            }
        }
        target->Slots[slotIndex].Key = key;
        target->Slots[slotIndex].Mods = mods;
        target->WantUpdateContent = true;
        HotbarMessage("Hotbar: bound " + KeyText(target->Slots[slotIndex]));
        return true;
    }

    for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
         gump = (CGump *)gump->m_Next)
    {
        if (gump->GumpType != GT_HOTBAR || gump->RemoveMark)
        {
            continue;
        }
        auto *bar = (CGumpHotbar *)gump;
        for (int i = 0; i < (int)bar->Slots.size(); i++)
        {
            if (bar->Slots[i].Key == key && bar->Slots[i].Mods == mods)
            {
                if (!repeat) // holding the key must not spam the action
                {
                    bar->Fire(i);
                }
                return true;
            }
        }
    }
    return false;
}

bool CGumpHotbar::AbsorbIcon(CGump *icon)
{
    if (icon == nullptr)
    {
        return false;
    }
    const int mx = g_MouseManager.Position.X;
    const int my = g_MouseManager.Position.Y;
    CGumpHotbar *bar = FindAt(mx, my);
    if (bar == nullptr)
    {
        return false;
    }

    HotbarSlot slot;
    switch (icon->GumpType)
    {
        case GT_SPELL:
        {
            slot.Kind = HSK_SPELL;
            slot.A = icon->Graphic;
            slot.B = (uint16_t)((CGumpSpell *)icon)->SpellType;
            break;
        }
        case GT_SKILL:
        {
            slot.Kind = HSK_SKILL;
            slot.A = (uint16_t)icon->Serial;
            break;
        }
        case GT_ABILITY:
        {
            slot.Kind = HSK_ABILITY;
            slot.A = icon->Serial != 0 ? 1 : 0;
            break;
        }
        default:
            return false;
    }

    bar->SetSlot(bar->SlotAt(mx, my), slot);
    icon->RemoveMark = true;
    return true;
}

void CGumpHotbar::SetSlot(int index, const HotbarSlot &slot)
{
    if (index < 0 || index >= (int)Slots.size())
    {
        return;
    }
    // the key binding belongs to the slot position, not to its content
    const uint32_t key = Slots[index].Key;
    const uint8_t mods = Slots[index].Mods;
    Slots[index] = slot;
    if (slot.Key == 0)
    {
        Slots[index].Key = key;
        Slots[index].Mods = mods;
    }
    WantUpdateContent = true;
}

void CGumpHotbar::Fire(int index)
{
    if (index < 0 || index >= (int)Slots.size() || g_Player == nullptr)
    {
        return;
    }
    const HotbarSlot &slot = Slots[index];
    switch (slot.Kind)
    {
        case HSK_SPELL:
        {
            if (const Spell *spell = SlotSpell(slot))
            {
                if ((slot.B & HOTBAR_SPELL_DISARM) != 0 && HandsFull())
                {
                    CastWhenDisarmed(spell->Id);
                }
                else
                {
                    g_Game.CastSpell(spell->Id);
                }
            }
            break;
        }
        case HSK_SKILL:
        {
            CSkill *skill = g_SkillsManager.Get(slot.A);
            if (skill != nullptr && skill->Button)
            {
                g_Game.UseSkill(slot.A);
            }
            break;
        }
        case HSK_ITEM:
        {
            CGameItem *item = FindItem(g_Player, slot.A, slot.B);
            if (item == nullptr && slot.B != 0)
            {
                item = FindItem(g_Player, slot.A, 0);
            }
            if (item != nullptr)
            {
                g_Game.DoubleClick(item->Serial);
            }
            break;
        }
        case HSK_ABILITY:
        {
            CGumpAbility::OnAbilityUse(slot.A & 1);
            break;
        }
        case HSK_ACTION:
        {
            if (slot.A == HA_ATTACK_NEAREST)
            {
                AttackNearest();
            }
            else if (slot.A < HA_COUNT && ACTIONS[slot.A].Say != nullptr)
            {
                SendConsoleText(ACTIONS[slot.A].Say);
            }
            else if (slot.A > HA_NONE && slot.A < HA_COUNT)
            {
                RunClientAction(ACTIONS[slot.A].Code, ACTIONS[slot.A].Sub);
            }
            break;
        }
#if defined(XUO_ASSISTANT)
        case HSK_MACRO:
        {
            bool found = false;
            for (const auto &macro : xuoassist::g_AssistantConfig.Macros())
            {
                found = found || macro.Name == slot.Name;
            }
            if (!found)
            {
                HotbarMessage("Hotbar: no assistant macro named " + slot.Name);
                break;
            }
            xuoassist::g_MacroExecutor.Play(slot.Name, false);
            break;
        }
        case HSK_DRESS:
        {
            if (auto *set = xuoassist::g_AssistantConfig.GetDressSet(slot.Name))
            {
                xuoassist::g_DressAgent.DressSet(set);
            }
            break;
        }
        case HSK_UNDRESS:
        {
            xuoassist::g_DressAgent.Undress();
            break;
        }
        case HSK_DISARM:
        {
            xuoassist::g_DressAgent.Disarm();
            break;
        }
        case HSK_GEAR:
        {
            // the snapshot replays through the dress agent like a dress set
            xuoassist::CDressSetEntry set;
            int toEquip = 0;
            int missing = 0;
            for (const auto &pair : GearPairs(slot.Name))
            {
                set.m_Items[pair.first] = pair.second;
                CGameItem *worn = g_Player->FindLayer(pair.first);
                if (worn != nullptr && worn->Serial == pair.second)
                {
                    continue;
                }
                if (g_World->FindWorldItem(pair.second) == nullptr)
                {
                    missing++; // in an unopened container, the bank or gone
                }
                else
                {
                    toEquip++;
                }
            }
            if (toEquip == 0 && missing == 0)
            {
                HotbarMessage("Gear: already wearing this set");
                break;
            }
            if (missing != 0)
            {
                HotbarMessage(
                    "Gear: " + str_from(missing) +
                    " item(s) not in sight - open the bag they are in");
            }
            if (toEquip != 0)
            {
                HotbarMessage("Gear: equipping " + str_from(toEquip) + " item(s)");
                xuoassist::g_DressAgent.DressSet(&set);
            }
            break;
        }
        case HSK_ARM_TOGGLE:
        {
            if (HandsFull())
            {
                RememberHands();
                xuoassist::g_DressAgent.Disarm();
            }
            else if (s_HandSerials[0] != 0 || s_HandSerials[1] != 0)
            {
                xuoassist::CDressSetEntry set;
                set.m_Items[OL_1_HAND] = s_HandSerials[0];
                set.m_Items[OL_2_HAND] = s_HandSerials[1];
                xuoassist::g_DressAgent.DressSet(&set);
            }
            break;
        }
#endif
        default:
            break;
    }
    m_NextStateCheck = 0; // refresh tint/counts right after the action
}

void CGumpHotbar::CastWhenDisarmed(int spellId)
{
#if defined(XUO_ASSISTANT)
    RememberHands();
    xuoassist::g_DressAgent.Disarm();
    m_PendingCast = spellId;
    m_PendingCastDeadline = g_Ticks + 3000;
#else
    g_Game.CastSpell(spellId);
#endif
}

astr_t CGumpHotbar::SlotLabel(const HotbarSlot &slot) const
{
    switch (slot.Kind)
    {
        case HSK_SKILL:
        {
            CSkill *skill = g_SkillsManager.Get(slot.A);
            return skill != nullptr ? skill->Name : astr_t("Skill");
        }
        case HSK_MACRO:
            return slot.Name;
        case HSK_DRESS:
            return slot.Name;
        case HSK_UNDRESS:
            return "Undress";
        case HSK_DISARM:
            return "Disarm";
        case HSK_GEAR:
            return "Gear";
        case HSK_ARM_TOGGLE:
            return HandsFull() ? "Disarm" : "Arm";
        case HSK_ACTION:
            return slot.A < HA_COUNT ? ACTIONS[slot.A].Label : "?";
        default:
            return {};
    }
}

uint32_t CGumpHotbar::ComputeStateHash() const
{
    uint32_t hash = 2166136261u;
    auto mix = [&hash](uint32_t v)
    {
        hash ^= v;
        hash *= 16777619u;
    };
    for (const auto &slot : Slots)
    {
        switch (slot.Kind)
        {
            case HSK_SPELL:
            {
                const Spell *spell = SlotSpell(slot);
                mix(spell != nullptr && CGumpSpell::IsSpellActive(spell->Id) ? 1u : 0u);
                break;
            }
            case HSK_ABILITY:
                mix(g_Ability[slot.A & 1]);
                break;
            case HSK_ITEM:
                mix(g_Player != nullptr ? CountItems(g_Player, slot.A, slot.B) : 0u);
                break;
            case HSK_ARM_TOGGLE:
                mix(HandsFull() ? 1u : 2u);
                break;
            default:
                mix(0);
                break;
        }
    }
    return hash;
}

void CGumpHotbar::PrepareContent()
{
    // disarm-to-cast: cast as soon as the server shows empty hands (or give
    // up waiting and let the server decide)
    if (m_PendingCast >= 0)
    {
#if defined(XUO_ASSISTANT)
        const bool waiting = xuoassist::g_DressAgent.Active() || HandsFull();
#else
        const bool waiting = false;
#endif
        if (!waiting || g_Ticks >= m_PendingCastDeadline)
        {
            g_Game.CastSpell(m_PendingCast);
            m_PendingCast = -1;
            m_NextStateCheck = 0;
        }
    }

    if (g_Ticks < m_NextStateCheck)
    {
        return;
    }
    m_NextStateCheck = g_Ticks + 250;
    const uint32_t hash = ComputeStateHash();
    if (hash != m_StateHash)
    {
        m_StateHash = hash;
        WantUpdateContent = true;
    }
}

void CGumpHotbar::AddKeyLabel(const HotbarSlot &slot, int x, int y)
{
    if (slot.Key == 0)
    {
        return;
    }
    auto *text = (CGUIText *)Add(new CGUIText(LABEL_HUE, 0, 0));
    text->CreateTextureA(9, KeyText(slot));
    text->SetX(x + 2);
    text->SetY(y + SLOT_SIZE - 2 - text->m_Texture.Height);
}

void CGumpHotbar::AddSlotContent(int index, int x, int y)
{
    const HotbarSlot &slot = Slots[index];
    if (slot.Icon != 0 && slot.Kind != HSK_EMPTY && slot.Kind != HSK_ITEM)
    {
        // a chosen icon replaces the kind's own look; the active tint and
        // the disarm tag still apply
        auto *pic = (CGUIGumppic *)Add(new CGUIGumppic(slot.Icon, x, y));
        const Spell *spell = slot.Kind == HSK_SPELL ? SlotSpell(slot) : nullptr;
        if ((spell != nullptr && CGumpSpell::IsSpellActive(spell->Id)) ||
            (slot.Kind == HSK_ABILITY && (g_Ability[slot.A & 1] & 0x80) != 0))
        {
            pic->Color = ACTIVE_HUE;
        }
        if (slot.Kind == HSK_SPELL && (slot.B & HOTBAR_SPELL_DISARM) != 0)
        {
            auto *tag = (CGUIText *)Add(new CGUIText(COUNT_HUE, x + 2, y + 1));
            tag->CreateTextureA(9, "D");
        }
        return;
    }
    switch (slot.Kind)
    {
        case HSK_SPELL:
        {
            auto *pic = (CGUIGumppic *)Add(new CGUIGumppic(slot.A, x, y));
            const Spell *spell = SlotSpell(slot);
            if (spell != nullptr && CGumpSpell::IsSpellActive(spell->Id))
            {
                pic->Color = ACTIVE_HUE;
            }
            if ((slot.B & HOTBAR_SPELL_DISARM) != 0)
            {
                auto *tag = (CGUIText *)Add(new CGUIText(COUNT_HUE, x + 2, y + 1));
                tag->CreateTextureA(9, "D");
            }
            break;
        }
        case HSK_ABILITY:
        {
            auto *pic = (CGUIGumppic *)Add(new CGUIGumppic(AbilityGraphic(slot.A), x, y));
            if ((g_Ability[slot.A & 1] & 0x80) != 0)
            {
                pic->Color = ACTIVE_HUE;
            }
            break;
        }
        case HSK_ITEM:
        {
            auto *pic = new CGUITilepic(slot.A, slot.B, 0, 0);
            const CSize size = pic->GetSize();
            pic->SetX(x + (SLOT_SIZE - size.Width) / 2);
            pic->SetY(y + (SLOT_SIZE - size.Height) / 2);
            Add(pic);
            const uint32_t count = g_Player != nullptr ? CountItems(g_Player, slot.A, slot.B) : 0;
            auto *text = (CGUIText *)Add(new CGUIText(count != 0 ? COUNT_HUE : ACTIVE_HUE, 0, 0));
            text->CreateTextureA(9, str_from((int)count));
            text->SetX(x + SLOT_SIZE - 2 - text->m_Texture.Width);
            text->SetY(y + SLOT_SIZE - 2 - text->m_Texture.Height);
            break;
        }
        case HSK_ACTION:
        {
            if (slot.A < HA_COUNT && ACTIONS[slot.A].Art != 0)
            {
                auto *pic = new CGUITilepic(ACTIONS[slot.A].Art, 0, 0, 0);
                const CSize size = pic->GetSize();
                pic->SetX(x + (SLOT_SIZE - size.Width) / 2);
                pic->SetY(y + (SLOT_SIZE - size.Height) / 2 - 4);
                Add(pic);
                auto *tag = (CGUIText *)Add(new CGUIText(COUNT_HUE, 0, 0));
                tag->CreateTextureA(9, ACTIONS[slot.A].Label);
                tag->SetX(x + SLOT_SIZE - 2 - tag->m_Texture.Width);
                tag->SetY(y + 1);
                break;
            }
            astr_t label = SlotLabel(slot);
            uint8_t font = g_FontManager.GetWidthA(1, label) > SLOT_SIZE - 4 ? 9 : 1;
            auto *text = (CGUIText *)Add(new CGUIText(0x0021, 0, 0));
            text->CreateTextureA(font, label);
            text->SetX(x + (SLOT_SIZE - text->m_Texture.Width) / 2);
            text->SetY(y + (SLOT_SIZE - text->m_Texture.Height) / 2);
            break;
        }
        case HSK_GEAR:
        {
            if (slot.A != 0)
            {
                auto *pic = new CGUITilepic(slot.A, slot.B, 0, 0);
                const CSize size = pic->GetSize();
                pic->SetX(x + (SLOT_SIZE - size.Width) / 2);
                pic->SetY(y + (SLOT_SIZE - size.Height) / 2);
                Add(pic);
                auto *tag = (CGUIText *)Add(new CGUIText(COUNT_HUE, x + 2, y + 1));
                tag->CreateTextureA(9, "Gear");
                break;
            }
            [[fallthrough]];
        }
        case HSK_SKILL:
        case HSK_MACRO:
        case HSK_DRESS:
        case HSK_UNDRESS:
        case HSK_DISARM:
        case HSK_ARM_TOGGLE:
        {
            const uint16_t hue = slot.Kind == HSK_SKILL   ? (uint16_t)LABEL_HUE
                                 : slot.Kind == HSK_MACRO ? (uint16_t)0x0044
                                                          : (uint16_t)COUNT_HUE;
            // one line, never wrapped mid-word: the small font when the
            // normal one does not fit, then trimmed to the slot width
            const int maxWidth = SLOT_SIZE - 4;
            astr_t label = SlotLabel(slot);
            uint8_t font = 1;
            if (g_FontManager.GetWidthA(font, label) > maxWidth)
            {
                font = 9;
            }
            while (label.size() > 1 && g_FontManager.GetWidthA(font, label) > maxWidth)
            {
                label.pop_back();
            }
            auto *text = (CGUIText *)Add(new CGUIText(hue, 0, 0));
            text->CreateTextureA(font, label);
            text->SetX(x + (SLOT_SIZE - text->m_Texture.Width) / 2);
            text->SetY(y + (SLOT_SIZE - text->m_Texture.Height) / 2);
            break;
        }
        default:
            break;
    }
}

void CGumpHotbar::BuildPicker()
{
    m_Picker.clear();
    auto add = [this](int action, const astr_t &label, const HotbarSlot &slot = HotbarSlot())
    {
        PickerEntry entry;
        entry.Action = action;
        entry.Label = label;
        entry.Slot = slot;
        m_Picker.push_back(entry);
    };

    if (m_PickerSlot >= 0 && m_PickerSlot < (int)Slots.size() &&
        Slots[m_PickerSlot].Kind != HSK_EMPTY)
    {
        add(PA_CLEAR, "Clear slot");
    }
#if defined(XUO_ASSISTANT)
    if (m_PickerSlot >= 0 && m_PickerSlot < (int)Slots.size() &&
        Slots[m_PickerSlot].Kind == HSK_SPELL)
    {
        add(PA_TOGGLE_DISARM,
            (Slots[m_PickerSlot].B & HOTBAR_SPELL_DISARM) != 0 ? "Disarm before casting: on"
                                                                : "Disarm before casting: off");
    }
    for (uint16_t a = HA_ATTACK_NEAREST; a < HA_COUNT; a++)
    {
        HotbarSlot slot;
        slot.Kind = HSK_ACTION;
        slot.A = a;
        add(PA_ASSIGN, astr_t("Action: ") + ACTIONS[a].Name, slot);
    }
    add(PA_COMBAT_PRESET, "Combat preset (keys 1-4)");
    add(PA_DECOR_BAR, "New decorating hotbar (lock / release / secure)");
    add(PA_NEW_MACRO, "New macro (opens the editor)");
    add(PA_SAVE_GEAR, "Save current gear here");
    {
        HotbarSlot slot;
        slot.Kind = HSK_ARM_TOGGLE;
        add(PA_ASSIGN, "Arm / Disarm toggle", slot);
    }
    for (const auto &set : xuoassist::g_AssistantConfig.m_DressSets)
    {
        HotbarSlot slot;
        slot.Kind = HSK_DRESS;
        slot.Name = set.Name;
        add(PA_ASSIGN, "Dress: " + set.Name, slot);
    }
    {
        HotbarSlot slot;
        slot.Kind = HSK_UNDRESS;
        add(PA_ASSIGN, "Undress", slot);
        slot.Kind = HSK_DISARM;
        add(PA_ASSIGN, "Disarm", slot);
    }
    for (const auto &macro : xuoassist::g_AssistantConfig.Macros())
    {
        HotbarSlot slot;
        slot.Kind = HSK_MACRO;
        slot.Name = macro.Name;
        add(PA_ASSIGN, "Macro: " + macro.Name, slot);
    }
#endif
    for (int i = 0; i < 2; i++)
    {
        HotbarSlot slot;
        slot.Kind = HSK_ABILITY;
        slot.A = (uint16_t)i;
        add(PA_ASSIGN, i == 0 ? "Primary ability" : "Secondary ability", slot);
    }
    if (m_PickerSlot >= 0 && m_PickerSlot < (int)Slots.size())
    {
        const HotbarSlot &current = Slots[m_PickerSlot];
        if (current.Kind != HSK_EMPTY && current.Kind != HSK_ITEM)
        {
            add(PA_CHOOSE_ICON, "Choose icon...");
            if (current.Icon != 0)
            {
                add(PA_RESET_ICON, "Reset icon");
            }
        }
        add(PA_SET_KEY,
            current.Key != 0 ? "Change key (" + KeyText(current) + ")..." : "Set key...");
        if (current.Key != 0)
        {
            add(PA_CLEAR_KEY, "Clear key");
        }
    }
    if ((int)Slots.size() < MAX_SLOTS)
    {
        add(PA_ADD_SLOT, "Add a slot");
    }
    if ((int)Slots.size() > MIN_SLOTS)
    {
        add(PA_REMOVE_SLOT, "Remove last slot");
    }
    add(PA_NEW_BAR, "New hotbar");
    add(PA_CLOSE_BAR, "Close this hotbar");
}

void CGumpHotbar::UpdateContent()
{
    Clear();

    const int width = BarWidth();
    Add(new CGUIResizepic(0, 0x0A3C, 0, 0, width, BAR_HEIGHT));

    for (int i = 0; i < (int)Slots.size(); i++)
    {
        const int x = SlotX(i);
        Add(new CGUIColoredPolygone(0, 0, x - 1, BORDER - 1, SLOT_SIZE + 2, SLOT_SIZE + 2, 0xFF5A4A31));
        Add(new CGUIColoredPolygone(0, 0, x, BORDER, SLOT_SIZE, SLOT_SIZE, 0xFF181410));
        AddSlotContent(i, x, BORDER);
        AddKeyLabel(Slots[i], x, BORDER);
        if (s_BindSlot == i && s_BindBar == Serial)
        {
            Add(new CGUIColoredPolygone(0, 0, x, BORDER, SLOT_SIZE, 3, 0xFF00C0FF));
        }
        Add(new CGUIHitBox(ID_GHB_SLOT + i, x, BORDER, SLOT_SIZE, SLOT_SIZE));
    }

    if (m_IconSlot >= 0)
    {
        BuildIconGrid();
        return;
    }

    if (m_PickerSlot >= 0)
    {
        BuildPicker();
        const int top = BAR_HEIGHT;
        const int height = BORDER * 2 + (int)m_Picker.size() * PICKER_ROW;
        const int px = SlotX(m_PickerSlot < (int)Slots.size() ? m_PickerSlot : 0);
        Add(new CGUIResizepic(0, 0x0A3C, px, top, PICKER_WIDTH, height));
        int y = top + BORDER;
        for (int i = 0; i < (int)m_Picker.size(); i++)
        {
            const uint16_t hue = m_Picker[i].Action == PA_ASSIGN ? LABEL_HUE : COUNT_HUE;
            auto *text = (CGUIText *)Add(new CGUIText(hue, px + BORDER + 2, y + 1));
            text->CreateTextureA(1, m_Picker[i].Label, PICKER_WIDTH - BORDER * 2 - 4);
            Add(new CGUIHitBox(
                ID_GHB_PICKER + i, px + BORDER, y, PICKER_WIDTH - BORDER * 2, PICKER_ROW, true));
            y += PICKER_ROW;
        }
    }
}

void CGumpHotbar::BuildIconGrid()
{
    if (m_IconChoices.empty())
    {
        for (const auto &range : ICON_RANGES)
        {
            for (uint32_t id = range.first; id <= range.second; id++)
            {
                if (g_Game.ExecuteGump((uint16_t)id) != nullptr)
                {
                    m_IconChoices.push_back((uint16_t)id);
                }
            }
        }
    }
    const int perPage = ICON_COLUMNS * ICON_ROWS;
    const int pages = ((int)m_IconChoices.size() + perPage - 1) / perPage;
    if (m_IconPage >= pages)
    {
        m_IconPage = pages > 0 ? pages - 1 : 0;
    }

    const int top = BAR_HEIGHT;
    const int width = BORDER * 2 + ICON_COLUMNS * (SLOT_SIZE + SLOT_GAP) - SLOT_GAP;
    const int height = BORDER * 2 + ICON_ROWS * (SLOT_SIZE + SLOT_GAP) + PICKER_ROW;
    Add(new CGUIResizepic(0, 0x0A3C, 0, top, width, height));

    const int first = m_IconPage * perPage;
    for (int i = 0; i < perPage && first + i < (int)m_IconChoices.size(); i++)
    {
        const int cx = BORDER + (i % ICON_COLUMNS) * (SLOT_SIZE + SLOT_GAP);
        const int cy = top + BORDER + (i / ICON_COLUMNS) * (SLOT_SIZE + SLOT_GAP);
        Add(new CGUIGumppic(m_IconChoices[first + i], cx, cy));
        Add(new CGUIHitBox(ID_GHB_ICON + i, cx, cy, SLOT_SIZE, SLOT_SIZE, true));
    }

    const int rowY = top + BORDER + ICON_ROWS * (SLOT_SIZE + SLOT_GAP);
    auto addLink = [this, rowY](int id, int x, const astr_t &label)
    {
        auto *text = (CGUIText *)Add(new CGUIText(COUNT_HUE, x, rowY + 1));
        text->CreateTextureA(1, label);
        Add(new CGUIHitBox(id, x, rowY, text->m_Texture.Width + 4, PICKER_ROW, true));
    };
    if (m_IconPage > 0)
    {
        addLink(ID_GHB_ICON_PREV, BORDER, "< Prev");
    }
    addLink(ID_GHB_ICON_CANCEL, width / 2 - 24, "Cancel");
    if (m_IconPage + 1 < pages)
    {
        addLink(ID_GHB_ICON_NEXT, width - BORDER - 50, "Next >");
    }
}

void CGumpHotbar::InitToolTip()
{
    const int serial = (int)g_SelectedObject.Serial;
    const int index = serial - ID_GHB_SLOT;
    if (index < 0 || index >= (int)Slots.size())
    {
        return;
    }
    const HotbarSlot &slot = Slots[index];
    switch (slot.Kind)
    {
        case HSK_EMPTY:
            g_ToolTip.Set(L"Drop a spell, skill, ability or item here; right click for more", 150);
            break;
        case HSK_SPELL:
        {
            if (const Spell *spell = SlotSpell(slot))
            {
                g_ToolTip.Set(g_ClilocManager.Cliloc(g_Language)->GetW(spell->NameCliloc, true), 120);
            }
            break;
        }
        case HSK_ITEM:
        {
            g_ToolTip.Set(
                g_ClilocManager.Cliloc(g_Language)->GetW(1020000 + slot.A, true), 120);
            break;
        }
        case HSK_ABILITY:
        {
            g_ToolTip.Set(
                g_ClilocManager.Cliloc(g_Language)
                    ->GetW(1028838 + (g_Ability[slot.A & 1] & 0x7F) - 1, true),
                120);
            break;
        }
        case HSK_MACRO:
            g_ToolTip.Set(wstr_from("Macro: " + slot.Name), 150);
            break;
        case HSK_ACTION:
            g_ToolTip.Set(wstr_from(slot.A < HA_COUNT ? ACTIONS[slot.A].Name : "?"), 150);
            break;
        case HSK_DRESS:
            g_ToolTip.Set(wstr_from("Dress set: " + slot.Name), 150);
            break;
        case HSK_GEAR:
        {
            wstr_t text = L"Gear set:";
            for (const auto &pair : GearPairs(slot.Name))
            {
                CGameItem *item = g_World != nullptr ? g_World->FindWorldItem(pair.second) : nullptr;
                text += L"\n";
                text += item != nullptr
                            ? g_ClilocManager.Cliloc(g_Language)->GetW(1020000 + item->Graphic, true)
                            : wstr_t(L"(not in sight)");
            }
            g_ToolTip.Set(text, 200);
            break;
        }
        default:
            g_ToolTip.Set(wstr_from(SlotLabel(slot)), 150);
            break;
    }
}

void CGumpHotbar::DropItemInHand(int index)
{
    HotbarSlot slot;
    slot.Kind = HSK_ITEM;
    slot.A = g_ObjectInHand.Graphic;
    slot.B = g_ObjectInHand.Color;
    SetSlot(index, slot);

    // the item only lends its graphic: put it back where it was picked up
    const uint32_t container = g_ObjectInHand.Container;
    if (g_ObjectInHand.Layer != 0)
    {
        g_Game.EquipItem(container);
    }
    if (g_ObjectInHand.Enabled)
    {
        if (container != 0 && container != 0xFFFFFFFF)
        {
            g_Game.DropItem(container, g_ObjectInHand.X, g_ObjectInHand.Y, 0);
        }
        else
        {
            g_Game.DropItem(
                0xFFFFFFFF, g_ObjectInHand.X, g_ObjectInHand.Y, (char)g_ObjectInHand.Z);
        }
    }
}

void CGumpHotbar::OnLeftMouseButtonUp()
{
    const int mx = g_MouseManager.Position.X;
    const int my = g_MouseManager.Position.Y;

    if (g_ObjectInHand.Enabled)
    {
        const int index = SlotAt(mx, my);
        if (index >= 0)
        {
            DropItemInHand(index);
        }
        return;
    }

    CGump::OnLeftMouseButtonUp(); // picker hitboxes -> OnButton

    const int pressed = (int)g_PressedObject.LeftSerial - ID_GHB_SLOT;
    if (g_PressedObject.LeftGump != this || pressed < 0 || pressed >= (int)Slots.size())
    {
        return;
    }
    const CPoint2Di offset = g_MouseManager.LeftDroppedOffset();
    if (offset.X != 0 || offset.Y != 0 || SlotAt(mx, my) != pressed)
    {
        return;
    }
    if (m_PickerSlot >= 0)
    {
        m_PickerSlot = -1;
        WantUpdateContent = true;
        return;
    }
    Fire(pressed);
}

void CGumpHotbar::OnRightMouseButtonUp()
{
    const int index = SlotAt(g_MouseManager.Position.X, g_MouseManager.Position.Y);
    if (index >= 0 && index != m_PickerSlot)
    {
        m_PickerSlot = index;
    }
    else
    {
        m_PickerSlot = -1;
    }
    WantUpdateContent = true;
}

void CGumpHotbar::GUMP_BUTTON_EVENT_C
{
    if (m_IconSlot >= 0)
    {
        if (serial == ID_GHB_ICON_PREV)
        {
            m_IconPage--;
        }
        else if (serial == ID_GHB_ICON_NEXT)
        {
            m_IconPage++;
        }
        else if (serial == ID_GHB_ICON_CANCEL)
        {
            m_IconSlot = -1;
        }
        else if (serial >= ID_GHB_ICON)
        {
            const int choice = m_IconPage * ICON_COLUMNS * ICON_ROWS + (serial - ID_GHB_ICON);
            if (choice < (int)m_IconChoices.size() && m_IconSlot < (int)Slots.size())
            {
                Slots[m_IconSlot].Icon = m_IconChoices[choice];
            }
            m_IconSlot = -1;
        }
        WantUpdateContent = true;
        return;
    }

    const int index = serial - ID_GHB_PICKER;
    if (index < 0 || index >= (int)m_Picker.size())
    {
        return;
    }
    const PickerEntry entry = m_Picker[index];
    const int slotIndex = m_PickerSlot;
    m_PickerSlot = -1;
    WantUpdateContent = true;

    switch (entry.Action)
    {
        case PA_ASSIGN:
            SetSlot(slotIndex, entry.Slot);
            break;
        case PA_CLEAR:
            SetSlot(slotIndex, HotbarSlot());
            break;
        case PA_ADD_SLOT:
            if ((int)Slots.size() < MAX_SLOTS)
            {
                Slots.emplace_back();
            }
            break;
        case PA_REMOVE_SLOT:
            if ((int)Slots.size() > MIN_SLOTS)
            {
                Slots.pop_back();
            }
            break;
        case PA_NEW_BAR:
            g_GumpManager.AddGump(
                new CGumpHotbar(NextFreeSerial(), (short)m_X, (short)(m_Y - BAR_HEIGHT - 4)));
            break;
        case PA_DECOR_BAR:
        {
            auto *bar = new CGumpHotbar(NextFreeSerial(), (short)m_X, (short)(m_Y - BAR_HEIGHT - 4), 4);
            const uint16_t house[4] = { HA_LOCK_DOWN, HA_RELEASE, HA_SECURE, HA_UNSECURE };
            for (int i = 0; i < 4; i++)
            {
                bar->Slots[i].Kind = HSK_ACTION;
                bar->Slots[i].A = house[i];
            }
            g_GumpManager.AddGump(bar);
            break;
        }
        case PA_CLOSE_BAR:
            RemoveMark = true;
            break;
        case PA_SAVE_GEAR:
        {
            if (g_Player == nullptr)
            {
                break;
            }
            HotbarSlot slot;
            slot.Kind = HSK_GEAR;
            for (auto *item = (CGameItem *)g_Player->m_Items; item != nullptr;
                 item = (CGameItem *)item->m_Next)
            {
                const int layer = item->Layer;
                if (layer <= 0 || layer >= OL_MOUNT || layer == OL_BACKPACK ||
                    layer == OL_HAIR || layer == OL_BEARD)
                {
                    continue;
                }
                if (!slot.Name.empty())
                {
                    slot.Name += ";";
                }
                slot.Name += str_from(layer) + "." + std::to_string(item->Serial);
            }
            for (int layer : { (int)OL_1_HAND, (int)OL_2_HAND, (int)OL_TORSO, (int)OL_ROBE,
                               (int)OL_TUNIC, (int)OL_SHIRT })
            {
                if (CGameItem *item = g_Player->FindLayer(layer))
                {
                    slot.A = item->Graphic;
                    slot.B = item->Color;
                    break;
                }
            }
            SetSlot(slotIndex, slot);
            HotbarMessage("Gear: saved the current equipment to this slot");
            break;
        }
        case PA_NEW_MACRO:
        {
#if defined(XUO_ASSISTANT)
            const int macroIndex = xuoassist::TabMacros_NewMacroFocused();
            const auto &macros = xuoassist::g_AssistantConfig.Macros();
            if (macroIndex >= 0 && macroIndex < (int)macros.size())
            {
                HotbarSlot slot;
                slot.Kind = HSK_MACRO;
                slot.Name = macros[macroIndex].Name;
                SetSlot(slotIndex, slot);
                AssistantWindow_Show(true);
                HotbarMessage(
                    "Hotbar: created " + slot.Name +
                    " - record or add its actions in the assistant Macros tab");
            }
#endif
            break;
        }
        case PA_COMBAT_PRESET:
        {
            while ((int)Slots.size() < 4)
            {
                Slots.emplace_back();
            }
            HotbarSlot preset[4];
            preset[0].Kind = HSK_ABILITY;
            preset[0].A = 0;
            preset[1].Kind = HSK_ABILITY;
            preset[1].A = 1;
            preset[2].Kind = HSK_ACTION;
            preset[2].A = HA_BANDAGE_SELF;
            preset[3].Kind = HSK_ACTION;
            preset[3].A = HA_ATTACK_NEAREST;
            const SDL_Keycode keys[4] = { SDLK_1, SDLK_2, SDLK_3, SDLK_4 };
            for (int i = 0; i < 4; i++)
            {
                // the keys move here from wherever they were bound
                for (auto *gump = (CGump *)g_GumpManager.m_Items; gump != nullptr;
                     gump = (CGump *)gump->m_Next)
                {
                    if (gump->GumpType != GT_HOTBAR)
                    {
                        continue;
                    }
                    for (auto &other : ((CGumpHotbar *)gump)->Slots)
                    {
                        if (other.Key == (uint32_t)keys[i] && other.Mods == 0)
                        {
                            other.Key = 0;
                            gump->WantUpdateContent = true;
                        }
                    }
                }
                preset[i].Key = (uint32_t)keys[i];
                Slots[i] = preset[i];
            }
            HotbarMessage("Hotbar: combat preset on keys 1-4");
            break;
        }
        case PA_CHOOSE_ICON:
        {
            m_IconSlot = slotIndex;
            m_IconPage = 0;
            break;
        }
        case PA_RESET_ICON:
        {
            if (slotIndex >= 0 && slotIndex < (int)Slots.size())
            {
                Slots[slotIndex].Icon = 0;
            }
            break;
        }
        case PA_SET_KEY:
        {
            s_BindBar = Serial;
            s_BindSlot = slotIndex;
            HotbarMessage("Hotbar: press a key (F1, Ctrl+F2...) - Esc cancels, Backspace clears");
            break;
        }
        case PA_CLEAR_KEY:
        {
            if (slotIndex >= 0 && slotIndex < (int)Slots.size())
            {
                Slots[slotIndex].Key = 0;
                Slots[slotIndex].Mods = 0;
            }
            break;
        }
        case PA_TOGGLE_DISARM:
        {
            if (slotIndex >= 0 && slotIndex < (int)Slots.size() &&
                Slots[slotIndex].Kind == HSK_SPELL)
            {
                Slots[slotIndex].B ^= HOTBAR_SPELL_DISARM;
            }
            break;
        }
        default:
            break;
    }
}
