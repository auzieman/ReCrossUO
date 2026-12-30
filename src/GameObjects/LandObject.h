// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016 Hotride

#pragma once

#include <SDL3/SDL_rect.h>

#include "MapObject.h"
#include "Vector.h"

class CLandObject : public CMapObject
{
public:
    char MinZ = 0;
    char AverageZ = 0;
    // true - picture from texmaps, false - from art.mul
    bool IsStretched = false;
    uint16_t OriginalGraphic = 0;

private:
    int GetDirectionZ(int direction);

public:
    CLandObject(int serial, uint16_t graphic, uint16_t color, short x, short y, char z);

    SDL_Rect m_Rect;
#if defined(XUO_RENDER_COMPOSITING)
    // unused by the compositing renderer; plain zero-filled storage, so no
    // double constructor runs per tile (FPU traps on the e500v2)
    struct
    {
        double X, Y, Z;
    } m_Normals[4] = {};
    // corner brightness for sloped land (top, right, bottom, left; 256 =
    // 1.0), integer-lit in CMapBlock::CreateLandTextureRect like the GL shader
    uint16_t m_Light[4] = { 256, 256, 256, 256 };
#else
    CVector m_Normals[4];
#endif

    virtual void UpdateGraphicBySeason() override;
    int CalculateCurrentAverageZ(int direction);
    virtual void Draw(int x, int y) override;
    virtual void Select(int x, int y) override;
    bool IsLandObject() override { return true; }
    void UpdateZ(int zTop, int zRight, int zBottom);
    bool Ignored()
    {
        return (Graphic == 2 || Graphic == 0x1DB || (Graphic >= 0x1AE && Graphic <= 0x1B5));
    }
    virtual CLandObject *LandObjectPtr() override { return this; }
};
