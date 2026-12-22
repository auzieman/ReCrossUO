// SPDX-License-Identifier: AGPL-3.0-or-later

// Hotbar: an EC-style strip of one-click action slots. A slot holds a spell,
// skill, combat ability, backpack item (by graphic and hue), assistant macro
// or dress set. Slots are filled by dropping spell/skill/ability icons or an
// item onto them, or from the right-click picker; a left click fires the slot
// through the same entry points the icon gumps, hotkeys and assistant use.

#pragma once

#include "Gump.h"
#include <vector>

enum HOTBAR_SLOT_KIND : uint8_t
{
    HSK_EMPTY = 0,
    HSK_SPELL,   // A = spell icon graphic, B = SPELLBOOK_TYPE | HOTBAR_SPELL_DISARM
    HSK_SKILL,   // A = skill index
    HSK_ITEM,    // A = item graphic, B = hue (0 = any)
    HSK_ABILITY, // A = 0 primary / 1 secondary weapon ability
    HSK_MACRO,   // Name = assistant macro name
    HSK_DRESS,   // Name = assistant dress set name
    HSK_UNDRESS,
    HSK_DISARM,
    HSK_GEAR,       // Name = "layer.serial;..." equipment snapshot
    HSK_ARM_TOGGLE, // disarm (remembering the hands) / re-arm
    HSK_ACTION,     // A = HOTBAR_ACTION built-in client action
    HSK_COUNT
};

// spell slot flag: empty the hands before casting
static constexpr uint16_t HOTBAR_SPELL_DISARM = 0x0100;

// built-in one-click actions (the client macro actions, no macro needed)
enum HOTBAR_ACTION : uint16_t
{
    HA_NONE = 0,
    HA_ATTACK_NEAREST,
    HA_ATTACK_LAST,
    HA_BANDAGE_SELF,
    HA_BANDAGE_TARGET,
    HA_WAR_PEACE,
    HA_LAST_SPELL,
    HA_LAST_SKILL,
    HA_LAST_OBJECT,
    HA_ALL_NAMES,
    HA_SELECT_NEAREST,
    HA_LOCK_DOWN, // house speech commands: the server answers with a target
    HA_RELEASE,
    HA_SECURE,
    HA_UNSECURE,
    HA_COUNT
};

static constexpr uint8_t HOTBAR_MOD_ALT = 1;
static constexpr uint8_t HOTBAR_MOD_CTRL = 2;
static constexpr uint8_t HOTBAR_MOD_SHIFT = 4;

struct HotbarSlot
{
    uint8_t Kind = HSK_EMPTY;
    uint16_t A = 0;
    uint16_t B = 0;
    astr_t Name;
    uint16_t Icon = 0; // chosen gump art, 0 = the kind's own look
    uint32_t Key = 0;  // SDL keycode, 0 = unbound
    uint8_t Mods = 0;  // HOTBAR_MOD_* bits for Key

    astr_t Encode() const;
    static HotbarSlot Decode(const astr_t &text);
};

class CGumpHotbar : public CGump
{
public:
    static constexpr int MIN_SLOTS = 1;
    static constexpr int MAX_SLOTS = 20;
    static constexpr int DEFAULT_SLOTS = 10;

    CGumpHotbar(uint32_t serial, short x, short y, int slotCount = DEFAULT_SLOTS);
    virtual ~CGumpHotbar() override = default;

    std::vector<HotbarSlot> Slots;

    // Save line payload after the common gump fields
    astr_t SaveFields() const;
    // fields[first..] as written by SaveFields
    void LoadFields(const std::vector<astr_t> &fields, size_t first);

    // Screen-space slot under (x, y), -1 when none
    int SlotAt(int x, int y) const;
    void SetSlot(int index, const HotbarSlot &slot);
    void Fire(int index);

    // A spell/skill/ability icon gump released over a hotbar slot is taken
    // into the slot and the icon gump is removed. Returns true when absorbed.
    static bool AbsorbIcon(CGump *icon);
    static CGumpHotbar *FindAt(int x, int y);
    static uint32_t NextFreeSerial();
    // game screen key hook (before client macros): fires the bound slot, or
    // takes the key while a slot is waiting for its binding. True = consumed.
    static bool HandleKey(uint32_t key, bool alt, bool ctrl, bool shift, bool repeat);

    virtual void InitToolTip() override;
    virtual void PrepareContent() override;
    virtual void UpdateContent() override;
    virtual void OnLeftMouseButtonUp() override;
    virtual void OnRightMouseButtonUp() override;
    GUMP_BUTTON_EVENT_H override;

private:
    struct PickerEntry
    {
        int Action = 0;
        HotbarSlot Slot;
        astr_t Label;
    };

    int m_PickerSlot = -1;
    int m_IconSlot = -1; // slot whose icon grid is open
    int m_IconPage = 0;
    std::vector<uint16_t> m_IconChoices;
    std::vector<PickerEntry> m_Picker;
    uint32_t m_NextStateCheck = 0;
    uint32_t m_StateHash = 0;
    int m_PendingCast = -1; // spell id waiting for the hands to empty
    uint32_t m_PendingCastDeadline = 0;

    int BarWidth() const;
    int SlotX(int index) const;
    uint32_t ComputeStateHash() const;
    astr_t SlotLabel(const HotbarSlot &slot) const;
    void BuildPicker();
    void BuildIconGrid();
    void AddKeyLabel(const HotbarSlot &slot, int x, int y);
    void AddSlotContent(int index, int x, int y);
    void DropItemInHand(int index);
    void CastWhenDisarmed(int spellId);
};
