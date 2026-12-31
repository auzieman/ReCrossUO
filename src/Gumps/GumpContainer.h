// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016 Hotride

#pragma once

#include "Gump.h"
#include "../TextEngine/TextRenderer.h"

class CGumpContainer : public CGump
{
    bool IsGameBoard = false;

private:
    uint32_t m_CorpseEyesTicks{ 0 };
    uint8_t m_CorpseEyesOffset{ 0 };

    CTextRenderer m_TextRenderer{ CTextRenderer() };

    CGUIGumppic *m_CorpseEyes{ nullptr };
    CGUIDataBox *m_DataBox{ nullptr };

    // Grid view (page 3): EC/ClassicUO-style cells with search and sort
    bool m_Grid{ false };
    int m_GridWidth{ 262 };
    int m_GridHeight{ 236 };
    int m_StartResizeWidth{ 0 };
    int m_StartResizeHeight{ 0 };
    CGUIResizepic *m_GridBackground{ nullptr };
    CGUIResizepic *m_GridSearchBackground{ nullptr };
    CGUITextEntry *m_GridSearch{ nullptr };
    CGUIText *m_GridSortText{ nullptr };
    CGUIHitBox *m_GridSortBox{ nullptr };
    CGUIText *m_GridCountText{ nullptr };
    CGUIHTMLGump *m_GridArea{ nullptr };
    CGUIDataBox *m_GridBox{ nullptr };
    CGUIResizeButton *m_GridResizer{ nullptr };

    void LayoutGrid();
    void UpdateGridContent(class CGameItem *container);
    void SetGrid(bool grid);

protected:
    virtual void CalculateGumpState() override;

public:
    CGumpContainer(uint32_t serial, uint32_t id, short x, short y);
    virtual ~CGumpContainer() override;

    static const uint32_t ID_GC_LOCK_MOVING;
    static const uint32_t ID_GC_MINIMIZE;
    static const uint32_t ID_GC_GRID_TOGGLE;
    static const uint32_t ID_GC_GRID_SORT;
    static const uint32_t ID_GC_GRID_SEARCH;
    static const uint32_t ID_GC_GRID_AREA;
    static const uint32_t ID_GC_GRID_RESIZE;

    CGUIGumppic *m_BodyGump{ nullptr };

    void UpdateItemCoordinates(class CGameObject *item);

    CTextRenderer *GetTextRenderer() override { return &m_TextRenderer; }

    virtual void PrepareTextures() override;
    virtual void PrepareContent() override;
    virtual void UpdateContent() override;
    virtual void InitToolTip() override;
    virtual void Draw() override;
    virtual CRenderObject *Select() override;

    GUMP_BUTTON_EVENT_H override;
    GUMP_RESIZE_START_EVENT_H override;
    GUMP_RESIZE_EVENT_H override;
    GUMP_RESIZE_END_EVENT_H override;

    virtual void OnTextInput(const TextEvent &ev) override;
    virtual void OnKeyDown(const KeyEvent &ev) override;

    virtual void OnLeftMouseButtonUp() override;
    virtual bool OnLeftMouseButtonDoubleClick() override;
};
