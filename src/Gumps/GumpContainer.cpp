// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016 Hotride

#include "GumpContainer.h"
#include "GUI/BaseGUI.h"
#include "GumpDrag.h"
#include "../CrossUO.h"
#include "../ToolTip.h"
#include "../Target.h"
#include "../PressedObject.h"
#include "../SelectedObject.h"
#include "../ClickObject.h"
#include "../GameWindow.h"
#include "../Container.h"
#include "../Managers/MouseManager.h"
#include "../Managers/ConfigManager.h"
#include "../Managers/GumpManager.h"
#include "../GameObjects/GameItem.h"
#include "../GameObjects/GameWorld.h"
#include "../GameObjects/ObjectOnCursor.h"
#include "../GameObjects/GamePlayer.h"
#include "../Utility/PerfMarker.h"
#include "../Renderer/RenderAPI.h"
#include "../Renderer/RenderShader.h" // g_ColorizerShader and friends
#include "../TextEngine/EntryText.h"
#include <xuocore/uodata.h>
#include <common/str.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

const uint32_t CGumpContainer::ID_GC_LOCK_MOVING = 0xFFFFFFFE;
const uint32_t CGumpContainer::ID_GC_MINIMIZE = 0xFFFFFFFF;
const uint32_t CGumpContainer::ID_GC_GRID_TOGGLE = 0xFFFFFFFD;
const uint32_t CGumpContainer::ID_GC_GRID_SORT = 0xFFFFFFFC;
const uint32_t CGumpContainer::ID_GC_GRID_SEARCH = 0xFFFFFFFB;
const uint32_t CGumpContainer::ID_GC_GRID_AREA = 0xFFFFFFFA;
const uint32_t CGumpContainer::ID_GC_GRID_RESIZE = 0xFFFFFFF9;

namespace
{
// Grid cells hold the art at 1:1, centred: scaled quads take the slow
// float path in the CompositeTags renderer (FPU traps on the A1222).
const int GRID_CELL = 44;
const int GRID_GAP = 2;
const int GRID_PITCH = GRID_CELL + GRID_GAP;
const int GRID_TOP = 34;
const int GRID_BOTTOM = 22;
const int GRID_MIN_WIDTH = 160;
const int GRID_MIN_HEIGHT = 130;

enum GRID_SORT
{
    GS_TYPE = 0,
    GS_NAME,
    GS_HUE,
    GS_AMOUNT,
    GS_COUNT
};

const char *const s_GridSortNames[GS_COUNT] = { "Sort: type", "Sort: name", "Sort: hue",
                                                "Sort: amount" };

astr_t GridItemName(CGameItem *obj)
{
    astr_t name = obj->GetName();
    if (name.empty() && obj->Graphic < g_Data.m_Static.size())
    {
        const char *tileName = g_Data.m_Static[obj->Graphic].Name;
        name.assign(tileName, strnlen(tileName, sizeof(g_Data.m_Static[obj->Graphic].Name)));
    }
    return name;
}

// the gump's own controls use serials at the top of the range
bool IsGumpControl(uint32_t serial)
{
    return serial >= CGumpContainer::ID_GC_GRID_RESIZE;
}

bool GridCanUse(uint16_t id)
{
    // game boards place pieces by position; the grid would scramble them
    return id != 0x091A && id != 0x092E;
}
} // namespace

CGumpContainer::CGumpContainer(uint32_t serial, uint32_t id, short x, short y)
    : CGump(GT_CONTAINER, serial, x, y)
    , IsGameBoard(id == 0x091A || id == 0x092E)
{
    Page = 1;
    m_Locker.Serial = ID_GC_LOCK_MOVING;
    ID = id;

    Add(new CGUIPage(1));
    Add(new CGUIGumppic(0x0050, 0, 0));

    Add(new CGUIPage(2));

    m_BodyGump = (CGUIGumppic *)Add(new CGUIGumppic((uint16_t)ID, 0, 0));
    if (GridCanUse((uint16_t)ID))
    {
        Add(new CGUIButton(ID_GC_GRID_TOGGLE, 0x00D2, 0x00D3, 0x00D3, -4, -4));
    }

    if (ID == 0x0009)
    {
        if (m_CorpseEyesTicks < g_Ticks)
        {
            m_CorpseEyesOffset = static_cast<uint8_t>((uint8_t)m_CorpseEyesOffset == 0u);
            m_CorpseEyesTicks = g_Ticks + 750;
        }

        m_CorpseEyes = (CGUIGumppic *)Add(new CGUIGumppic(0x0045, 45, 30));
    }

    if (ID == 0x003C)
    {
        CGUIHitBox *box = (CGUIHitBox *)Add(new CGUIHitBox(ID_GC_MINIMIZE, 106, 162, 16, 16, true));
        box->ToPage = 1;
    }

    Add(new CGUIShader(&g_ColorizerShader, true));

    m_DataBox = (CGUIDataBox *)Add(new CGUIDataBox());

    Add(new CGUIShader(&g_ColorizerShader, false));

    Add(new CGUIPage(3));
    m_GridBackground =
        (CGUIResizepic *)Add(new CGUIResizepic(0, 0x0A28, 0, 0, m_GridWidth, m_GridHeight));
    Add(new CGUIButton(ID_GC_GRID_TOGGLE, 0x00D2, 0x00D3, 0x00D3, 10, 10));
    m_GridSearchBackground =
        (CGUIResizepic *)Add(new CGUIResizepic(0, 0x0BB8, 30, 8, m_GridWidth - 120, 22));
    m_GridSearch = (CGUITextEntry *)Add(
        new CGUITextEntry(ID_GC_GRID_SEARCH, 0x0386, 0x0386, 0x0386, 34, 10, 0, false, 1));
    m_GridSearch->CheckOnSerial = true;
    m_GridSearch->m_Entry.MaxLength = 24;
    m_GridSortText = (CGUIText *)Add(new CGUIText(0x0481, m_GridWidth - 84, 11));
    m_GridSortBox =
        (CGUIHitBox *)Add(new CGUIHitBox(ID_GC_GRID_SORT, m_GridWidth - 86, 8, 78, 22, true));
    m_GridCountText = (CGUIText *)Add(new CGUIText(0x0481, 12, m_GridHeight - 20));
    Add(new CGUIShader(&g_ColorizerShader, true));
    m_GridArea = (CGUIHTMLGump *)Add(new CGUIHTMLGump(
        ID_GC_GRID_AREA,
        0,
        8,
        GRID_TOP,
        m_GridWidth - 16,
        m_GridHeight - GRID_TOP - GRID_BOTTOM,
        false,
        true));
    m_GridBox = (CGUIDataBox *)m_GridArea->Add(new CGUIDataBox());
    Add(new CGUIShader(&g_ColorizerShader, false));
    m_GridResizer = (CGUIResizeButton *)Add(new CGUIResizeButton(
        ID_GC_GRID_RESIZE, 0x082E, 0x082F, 0x082F, m_GridWidth - 16, m_GridHeight - 14));

    m_Grid = g_ConfigManager.GridContainers && GridCanUse((uint16_t)ID);
}

CGumpContainer::~CGumpContainer()
= default;

void CGumpContainer::UpdateItemCoordinates(CGameObject *item)
{
    if (Graphic < g_Container.size())
    {
        const auto &cont = g_Container[Graphic];
        if (item->GetX() < cont.MinX)
        {
            item->SetX(cont.MinX);
        }

        if (item->GetY() < cont.MinY)
        {
            item->SetY(cont.MinY);
        }

        if (item->GetX() > cont.MinX + cont.MaxX)
        {
            item->SetX(cont.MinX + cont.MaxX);
        }

        if (item->GetY() > cont.MinY + cont.MaxY)
        {
            item->SetY(cont.MinY + cont.MaxY);
        }
    }
}

void CGumpContainer::SetGrid(bool grid)
{
    grid = grid && GridCanUse((uint16_t)ID);
    if (m_Grid == grid)
    {
        return;
    }
    m_Grid = grid;
    // the last choice becomes the default for containers opened later
    g_ConfigManager.GridContainers = grid;
    if (!grid && g_EntryPointer == &m_GridSearch->m_Entry)
    {
        g_EntryPointer = nullptr;
    }
    Minimized = false;
    WantUpdateContent = true;
    WantRedraw = true;
}

void CGumpContainer::LayoutGrid()
{
    m_GridBackground->Width = m_GridWidth;
    m_GridBackground->Height = m_GridHeight;
    m_GridSearchBackground->Width = m_GridWidth - 120;
    m_GridSortText->SetX(m_GridWidth - 84);
    m_GridSortBox->SetX(m_GridWidth - 86);
    m_GridCountText->SetY(m_GridHeight - 20);
    m_GridResizer->SetX(m_GridWidth - 16);
    m_GridResizer->SetY(m_GridHeight - 14);

    // the HTML gump has no width update: rebuild its scroller at the new size
    m_GridArea->Width = m_GridWidth - 16;
    m_GridArea->Height = m_GridHeight - GRID_TOP - GRID_BOTTOM;
    m_GridArea->Initalize();
    m_GridBox = (CGUIDataBox *)m_GridArea->Add(new CGUIDataBox());
    WantUpdateContent = true;
}

void CGumpContainer::UpdateGridContent(CGameItem *container)
{
    struct GridEntry
    {
        CGameItem *Item;
        astr_t Name; // lower case
    };

    const astr_t filter = str_lower(m_GridSearch->m_Entry.GetTextA());
    std::vector<GridEntry> entries;
    int total = 0;
    for (CGameItem *obj = (CGameItem *)container->m_Items; obj != nullptr;
         obj = (CGameItem *)obj->m_Next)
    {
        if (obj->Count == 0 ||
            !(obj->Layer == OL_NONE || (container->IsCorpse() && LAYER_UNSAFE[obj->Layer])))
        {
            continue;
        }
        total++;
        GridEntry entry{ obj, str_lower(GridItemName(obj)) };
        if (!filter.empty() && entry.Name.find(filter) == astr_t::npos)
        {
            continue;
        }
        entries.push_back(std::move(entry));
    }

    const uint8_t sort = g_ConfigManager.GridContainerSort % GS_COUNT;
    std::stable_sort(
        entries.begin(), entries.end(), [sort](const GridEntry &a, const GridEntry &b) {
            switch (sort)
            {
                case GS_NAME:
                {
                    if (a.Name != b.Name)
                    {
                        return a.Name < b.Name;
                    }
                    break;
                }
                case GS_HUE:
                    if (a.Item->Color != b.Item->Color)
                    {
                        return a.Item->Color < b.Item->Color;
                    }
                    break;
                case GS_AMOUNT:
                    if (a.Item->Count != b.Item->Count)
                    {
                        return a.Item->Count > b.Item->Count;
                    }
                    break;
                default:
                    break;
            }
            if (a.Item->Graphic != b.Item->Graphic)
            {
                return a.Item->Graphic < b.Item->Graphic;
            }
            if (a.Item->Color != b.Item->Color)
            {
                return a.Item->Color < b.Item->Color;
            }
            return a.Item->Serial < b.Item->Serial;
        });

    m_GridSortText->CreateTextureA(1, s_GridSortNames[sort]);
    astr_t countLine = str_from((int)entries.size());
    if ((int)entries.size() != total)
    {
        countLine += " of " + str_from(total);
    }
    countLine += total == 1 ? " item" : " items";
    m_GridCountText->CreateTextureA(1, countLine);

    m_GridBox->Clear();
    const int columns = std::max(1, (m_GridArea->Width - 16 + GRID_GAP) / GRID_PITCH);
    int index = 0;
    for (const auto &entry : entries)
    {
        CGameItem *obj = entry.Item;
        const int cellX = (index % columns) * GRID_PITCH;
        const int cellY = (index / columns) * GRID_PITCH;
        index++;

        m_GridBox->Add(
            new CGUIColoredPolygone(0, 0, cellX, cellY, GRID_CELL, GRID_CELL, 0x60000000));

        bool doubleDraw = false;
        const uint16_t graphic = obj->GetDrawGraphic(doubleDraw);
        int artX = cellX;
        int artY = cellY;
        auto *spr = g_Game.ExecuteStaticArt(graphic);
        if (spr != nullptr)
        {
            const int w = spr->Width + (doubleDraw ? 5 : 0);
            const int h = spr->Height + (doubleDraw ? 5 : 0);
            artX += w < GRID_CELL ? (GRID_CELL - w) / 2 : 0;
            artY += h < GRID_CELL ? (GRID_CELL - h) / 2 : 0;
        }
        auto *item = (CGUITilepicHightlighted *)m_GridBox->Add(new CGUITilepicHightlighted(
            obj->Serial, graphic, obj->Color & 0x3FFF, 0x0035, artX, artY, doubleDraw));
        item->PartialHue = IsPartialHue(g_Game.GetStaticFlags(graphic));

        if (obj->Count > 1)
        {
            auto *count = (CGUIText *)m_GridBox->Add(new CGUIText(0x0481, cellX + 2, cellY + 30));
            count->CreateTextureA(1, str_from((int)obj->Count));
        }
    }
    m_GridArea->CalculateDataSize();
}

void CGumpContainer::CalculateGumpState()
{
    CGump::CalculateGumpState();

    if (g_GumpPressed && g_PressedObject.LeftObject != nullptr &&
        g_PressedObject.LeftObject->IsText())
    {
        g_GumpMovingOffset.Reset();

        if (Minimized)
        {
            g_GumpTranslate.X = (float)MinimizedX;
            g_GumpTranslate.Y = (float)MinimizedY;
        }
        else
        {
            g_GumpTranslate.X = (float)m_X;
            g_GumpTranslate.Y = (float)m_Y;
        }
    }
}

void CGumpContainer::PrepareTextures()
{
    CGump::PrepareTextures();
    g_Game.ExecuteGumpPart(0x0045, 2); //Corpse eyes
}

void CGumpContainer::InitToolTip()
{
    if (!Minimized)
    {
        if (g_SelectedObject.Serial == ID_GC_MINIMIZE)
        {
            g_ToolTip.Set(L"Minimize the container gump");
        }
        else if (g_SelectedObject.Serial == ID_GC_LOCK_MOVING)
        {
            g_ToolTip.Set(L"Lock moving/closing the container gump");
        }
    }
    else
    {
        g_ToolTip.Set(L"Double click to maximize container gump");
    }
}

void CGumpContainer::PrepareContent()
{
    if (!g_Player->IsDead() &&
        GetTopObjDistance(g_Player, g_World->FindWorldObject(Serial)) <= DRAG_ITEMS_DISTANCE &&
        g_PressedObject.LeftGump == this && !g_ObjectInHand.Enabled &&
        !IsGumpControl(g_PressedObject.LeftSerial) &&
        g_MouseManager.LastLeftButtonClickTimer < g_Ticks)
    {
        CPoint2Di offset = g_MouseManager.LeftDroppedOffset();

        if (CanBeDraggedByOffset(offset) ||
            (g_MouseManager.LastLeftButtonClickTimer + g_MouseManager.DoubleClickDelay < g_Ticks))
        {
            CGameItem *selobj = g_World->FindWorldItem(g_PressedObject.LeftSerial);

            if (selobj != nullptr && selobj->IsStackable() && selobj->Count > 1 && !g_ShiftPressed)
            {
                CGumpDrag *newgump = new CGumpDrag(
                    g_PressedObject.LeftSerial,
                    g_MouseManager.Position.X - 80,
                    g_MouseManager.Position.Y - 38);

                g_GumpManager.AddGump(newgump);
                g_GameWindow.EmulateOnLeftMouseButtonDown();
                selobj->Dragged = true;
            }
            else if (selobj != nullptr)
            {
                //if (g_Target.IsTargeting())
                //    g_Target.SendCancelTarget();

                g_Game.PickupItem(selobj, 0, IsGameBoard);

                g_PressedObject.ClearLeft();

                WantRedraw = true;
            }
        }
    }

    if (ID == 0x09 && m_CorpseEyes != nullptr)
    {
        if (m_CorpseEyesTicks < g_Ticks)
        {
            m_CorpseEyesOffset = static_cast<uint8_t>((uint8_t)m_CorpseEyesOffset == 0u);
            m_CorpseEyesTicks = g_Ticks + 750;

            m_CorpseEyes->Graphic = 0x0045 + m_CorpseEyesOffset;
            WantRedraw = true;
        }
    }

    if (Minimized && !m_Grid)
    {
        if (Page != 1)
        {
            Page = 1;
            WantUpdateContent = true;
        }
    }
    else
    {
        const int page = m_Grid ? 3 : 2;
        if (Page != page)
        {
            Page = page;
            WantUpdateContent = true;
        }

        if (m_TextRenderer.CalculatePositions(false))
        {
            WantRedraw = true;
        }
    }
}

void CGumpContainer::UpdateContent()
{
    CGameItem *container = g_World->FindWorldItem(Serial);

    if (container == nullptr)
    {
        return;
    }

    if ((uint16_t)ID == 0x003C)
    {
        uint16_t graphic = (uint16_t)ID;

        CGameItem *backpack = g_Player->FindLayer(OL_BACKPACK);

        if (backpack != nullptr && backpack->Serial == Serial)
        {
            switch (g_ConfigManager.GetCharacterBackpackStyle())
            {
                case CBS_SUEDE:
                    graphic = 0x775E;
                    break;
                case CBS_POLAR_BEAR:
                    graphic = 0x7760;
                    break;
                case CBS_GHOUL_SKIN:
                    graphic = 0x7762;
                    break;
                default:
                    graphic = 0x003C;
                    break;
            }

            if (g_Game.ExecuteGump(graphic) == nullptr)
            {
                graphic = 0x003C;
            }

            m_BodyGump->Graphic = graphic;
        }
    }

    m_DataBox->Clear();

    IsGameBoard = (ID == 0x091A || ID == 0x092E);
    if (m_Grid)
    {
        UpdateGridContent(container);
        return;
    }

    for (CGameItem *obj = (CGameItem *)container->m_Items; obj != nullptr; obj = (CGameItem *)obj->m_Next)
    {
        int count = obj->Count;

        if ((obj->Layer == OL_NONE || (container->IsCorpse() && LAYER_UNSAFE[obj->Layer])) &&
            count > 0)
        {
            bool doubleDraw = false;
            uint16_t graphic = obj->GetDrawGraphic(doubleDraw);
            CGUIGumppicHightlighted *item = nullptr;

            if (IsGameBoard)
            {
                item = (CGUIGumppicHightlighted *)m_DataBox->Add(new CGUIGumppicHightlighted(
                    obj->Serial,
                    graphic - GAME_FIGURE_GUMP_OFFSET,
                    obj->Color & 0x3FFF,
                    0x0035,
                    obj->GetX(),
                    obj->GetY() - 20));
                item->PartialHue = false;
            }
            else
            {
                item = (CGUIGumppicHightlighted *)m_DataBox->Add(new CGUITilepicHightlighted(
                    obj->Serial,
                    graphic,
                    obj->Color & 0x3FFF,
                    0x0035,
                    obj->GetX(),
                    obj->GetY(),
                    doubleDraw));
                item->PartialHue = IsPartialHue(g_Game.GetStaticFlags(graphic));
            }
        }
    }
}

void CGumpContainer::Draw()
{
    ScopedPerfMarker(__FUNCTION__);

    CGump::Draw();

    if (!Minimized)
    {
        RenderAdd_SetModelViewTranslation(
            g_renderCmdList,
            SetModelViewTranslationCmd{ { g_GumpTranslate.X, g_GumpTranslate.Y, 0.0f } });

        g_FontColorizerShader.Enable();
        m_TextRenderer.Draw();
        g_FontColorizerShader.Disable();

        RenderAdd_SetModelViewTranslation(
            g_renderCmdList,
            SetModelViewTranslationCmd{ { -g_GumpTranslate.X, -g_GumpTranslate.Y, 0.0f } });
    }
}

CRenderObject *CGumpContainer::Select()
{
    CRenderObject *selected = CGump::Select();

    if (!Minimized)
    {
        CPoint2Di oldPos = g_MouseManager.Position;
        g_MouseManager.Position =
            CPoint2Di(oldPos.X - (int)g_GumpTranslate.X, oldPos.Y - (int)g_GumpTranslate.Y);

        m_TextRenderer.Select(this);

        g_MouseManager.Position = oldPos;
    }

    return selected;
}

void CGumpContainer::GUMP_BUTTON_EVENT_C
{
    if (!Minimized && serial == ID_GC_MINIMIZE && ID == 0x003C)
    {
        Minimized = true;
    }
    else if (serial == ID_GC_LOCK_MOVING)
    {
        LockMoving = !LockMoving;
        g_MouseManager.CancelDoubleClick = true;
    }
    else if (serial == ID_GC_GRID_TOGGLE)
    {
        SetGrid(!m_Grid);
        g_MouseManager.CancelDoubleClick = true;
    }
    else if (serial == ID_GC_GRID_SORT)
    {
        g_ConfigManager.GridContainerSort = (g_ConfigManager.GridContainerSort + 1) % GS_COUNT;
        WantUpdateContent = true;
        g_MouseManager.CancelDoubleClick = true;
    }
}

void CGumpContainer::GUMP_RESIZE_START_EVENT_C
{
    m_StartResizeWidth = m_GridWidth;
    m_StartResizeHeight = m_GridHeight;
}

void CGumpContainer::GUMP_RESIZE_EVENT_C
{
    if (m_StartResizeWidth == 0)
    {
        return;
    }
    const CPoint2Di offset = g_MouseManager.LeftDroppedOffset();
    const int width = std::max(GRID_MIN_WIDTH, m_StartResizeWidth + offset.X);
    const int height = std::max(GRID_MIN_HEIGHT, m_StartResizeHeight + offset.Y);
    if (width != m_GridWidth || height != m_GridHeight)
    {
        m_GridWidth = width;
        m_GridHeight = height;
        LayoutGrid();
        RecalculateSize();
        WantRedraw = true;
    }
}

void CGumpContainer::GUMP_RESIZE_END_EVENT_C
{
    m_StartResizeWidth = 0;
    m_StartResizeHeight = 0;
}

void CGumpContainer::OnTextInput(const TextEvent &ev)
{
    if (g_EntryPointer != &m_GridSearch->m_Entry)
    {
        return;
    }
    if ((int)g_EntryPointer->Length() < g_EntryPointer->MaxLength)
    {
        g_EntryPointer->Insert(EvChar(ev));
        WantUpdateContent = true;
        WantRedraw = true;
    }
}

void CGumpContainer::OnKeyDown(const KeyEvent &ev)
{
    if (g_EntryPointer != &m_GridSearch->m_Entry)
    {
        return;
    }
    const auto key = EvKey(ev);
    switch (key)
    {
        case KEY_ESCAPE:
            g_EntryPointer->Clear();
            WantUpdateContent = true;
            WantRedraw = true;
            break;
        case KEY_HOME:
        case KEY_END:
        case KEY_LEFT:
        case KEY_RIGHT:
        case KEY_BACK:
        case KEY_DELETE:
            g_EntryPointer->OnKey(this, key);
            WantUpdateContent = true;
            WantRedraw = true;
            break;
        default:
            break;
    }
}

void CGumpContainer::OnLeftMouseButtonUp()
{
    CGump::OnLeftMouseButtonUp();

    uint32_t dropContainer = Serial;
    uint32_t selectedSerial = g_SelectedObject.Serial;
    if (g_Target.IsTargeting() && !g_ObjectInHand.Enabled && (selectedSerial != 0u) &&
        !IsGumpControl(selectedSerial) && selectedSerial != ID_GC_LOCK_MOVING)
    {
        g_Target.SendTargetObject(selectedSerial);
        g_MouseManager.CancelDoubleClick = true;
        return;
    }

    bool canDrop =
        (GetTopObjDistance(g_Player, g_World->FindWorldObject(dropContainer)) <=
         DRAG_ITEMS_DISTANCE);
    if (canDrop && (selectedSerial != 0u) && !IsGumpControl(selectedSerial) &&
        selectedSerial != ID_GC_LOCK_MOVING)
    {
        canDrop = false;
        if (g_ObjectInHand.Enabled)
        {
            canDrop = true;
            CGameItem *target = g_World->FindWorldItem(selectedSerial);
            if (target != nullptr)
            {
                if (target->IsContainer())
                {
                    dropContainer = target->Serial;
                }
                else if (target->IsStackable() && target->Graphic == g_ObjectInHand.Graphic)
                {
                    dropContainer = target->Serial;
                }
                else
                {
                    switch (target->Graphic)
                    {
                        case 0x0EFA:
                        case 0x2253:
                        case 0x2252:
                        case 0x238C:
                        case 0x23A0:
                        case 0x2D50:
                        {
                            dropContainer = target->Serial;
                            break;
                        }
                        default:
                            break;
                    }
                }
            }
        }
    }

    if (!canDrop && g_ObjectInHand.Enabled)
    {
        g_Game.PlaySoundEffect(0x0051);
    }

    int x = g_MouseManager.Position.X - m_X;
    int y = g_MouseManager.Position.Y - m_Y;
    if (canDrop && g_ObjectInHand.Enabled)
    {
        const auto &c = g_Container[Graphic];
        if (m_Grid)
        {
            // grid cells are not container coordinates: scatter the drop
            // inside the classic gump area so the server accepts it
            x = c.MinX + (int)(g_Ticks % 40) + 40;
            y = c.MinY + (int)((g_Ticks / 40) % 30) + 30;
        }
        bool doubleDraw = false;
        uint16_t graphic = g_ObjectInHand.GetDrawGraphic(doubleDraw);
        auto *spr = g_Game.ExecuteStaticArt(graphic);
        if (IsGameBoard)
        {
            spr = g_Game.ExecuteGump(graphic - GAME_FIGURE_GUMP_OFFSET);
            y += 20;
        }

        if (spr != nullptr)
        {
            x -= (spr->Width / 2);
            y -= (spr->Height / 2);

            if (x + spr->Width > c.MaxX)
            {
                x = c.MaxX - spr->Width;
            }

            if (y + spr->Height > c.MaxY)
            {
                y = c.MaxY - spr->Height;
            }
        }

        if (x < c.MinX)
        {
            x = c.MinX;
        }

        if (y < c.MinY)
        {
            y = c.MinY;
        }

        if (dropContainer != Serial)
        {
            CGameItem *target = g_World->FindWorldItem(selectedSerial);
            if (target->IsContainer())
            {
                x = -1;
                y = -1;
            }
        }
        g_Game.DropItem(dropContainer, x, y, 0);
        g_MouseManager.CancelDoubleClick = true;
    }
    else if (!g_ObjectInHand.Enabled)
    {
        if (!g_ClickObject.Enabled)
        {
            CGameObject *clickTarget = g_World->FindWorldObject(selectedSerial);
            if (clickTarget != nullptr)
            {
                g_ClickObject.Init(clickTarget);
                g_ClickObject.Timer = g_Ticks + g_MouseManager.DoubleClickDelay;
                g_ClickObject.X = x;
                g_ClickObject.Y = y;
            }
        }
    }
}

bool CGumpContainer::OnLeftMouseButtonDoubleClick()
{
    bool result = false;
    if ((g_PressedObject.LeftSerial == 0u) && Minimized && ID == 0x003C)
    {
        Minimized = false;
        Page = 2;
        WantUpdateContent = true;
        result = true;
    }
    else if ((g_PressedObject.LeftSerial != 0u) && !IsGumpControl(g_PressedObject.LeftSerial) &&
             g_PressedObject.LeftSerial != ID_GC_LOCK_MOVING)
    {
        g_Game.DoubleClick(g_PressedObject.LeftSerial);
        FrameCreated = false;
        result = true;
    }
    return result;
}
