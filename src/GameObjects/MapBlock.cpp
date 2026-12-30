// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016 Hotride

#include <SDL3/SDL_timer.h>
#include <vector>
#include "MapBlock.h"
#include "LandObject.h"
#include "CustomHouseMultiObject.h"
#include "../CrossUO.h"
#include "../Managers/MapManager.h"
#include "../Managers/CustomHousesManager.h"
#include "../Gumps/GumpCustomHouse.h"
#include <xuocore/uodata.h>

CMapBlock::CMapBlock(int index)
    : Index(index)
    , LastAccessTime(SDL_GetTicks())
{
    for (int i = 0; i < 8; i++)
    {
        for (int j = 0; j < 8; j++)
        {
            Block[i][j] = nullptr;
        }
    }
}

CMapBlock::~CMapBlock()
{
#if defined(XUO_EMSC)
    // the deferred items outlive this block: drop their back-pointers so a
    // later delete does not unregister through a freed vector
    for (CRenderWorldObject *item : PendingRender)
    {
        item->PendingRenderBlock = nullptr;
    }
    PendingRender.clear();
#endif
    for (int i = 0; i < 8; i++)
    {
        for (int j = 0; j < 8; j++)
        {
            CMapObject *obj = Block[i][j];

            if (obj != nullptr)
            {
                CRenderWorldObject *render = GetRender((int)i, (int)j);

                while (render != nullptr)
                {
                    CRenderWorldObject *next = render->m_NextXY;
                    render->m_PrevXY = nullptr;
                    render->m_NextXY = nullptr;
                    render = next;
                }

                delete obj;
                Block[i][j] = nullptr;
            }
        }
    }

    m_Items = nullptr;
}

bool CMapBlock::HasNoExternalData()
{
    for (int x = 0; x < 8; x++)
    {
        for (int y = 0; y < 8; y++)
        {
            for (CRenderWorldObject *obj = GetRender((int)x, (int)y); obj != nullptr;
                 obj = obj->m_NextXY)
            {
                if (!obj->IsLandObject() && !obj->IsStaticObject())
                {
                    return false;
                }
            }
        }
    }

    return true;
}

uint16_t CMapBlock::GetRadarColor(int x, int y)
{
    CRenderWorldObject *obj = Block[x][y];

    while (obj != nullptr && obj->m_NextXY != nullptr)
    {
        obj = obj->m_NextXY;
    }

    for (; obj != nullptr; obj = obj->m_PrevXY)
    {
        if (obj->NoDrawTile)
        {
            continue;
        }

        switch (obj->RenderType)
        {
            case ROT_LAND_OBJECT:
            case ROT_STATIC_OBJECT:
                return 0;
            case ROT_MULTI_OBJECT:
                return obj->Graphic;
            default:
                break;
        }
    }
    return 0;
}

#if defined(XUO_RENDER_COMPOSITING)
namespace
{
struct LightVec
{
    int64_t x, y, z;
};

uint64_t LightSqrt(uint64_t v)
{
    uint64_t r = 0, bit = uint64_t(1) << 62;
    while (bit > v)
    {
        bit >>= 2;
    }
    while (bit != 0)
    {
        if (v >= r + bit)
        {
            v -= r + bit;
            r = (r >> 1) + bit;
        }
        else
        {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

// a x b, scaled to length 4096 (CVector Link + Merge + Normalize)
LightVec LightCross(const LightVec &a, const LightVec &b)
{
    LightVec c = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    const int64_t len = int64_t(LightSqrt(uint64_t(c.x * c.x + c.y * c.y + c.z * c.z)));
    if (len == 0)
    {
        return c;
    }
    return { c.x * 4096 / len, c.y * 4096 / len, c.z * 4096 / len };
}

uint16_t LightLevel(const LightVec &a, const LightVec &b, const LightVec &c, const LightVec &d)
{
    LightVec n = { a.x + b.x + c.x + d.x, a.y + b.y + c.y + d.y, a.z + b.z + c.z + d.z };
    const int64_t len = int64_t(LightSqrt(uint64_t(n.x * n.x + n.y * n.y + n.z * n.z)));
    if (len == 0)
    {
        return 256;
    }
    // normalize(-1, -1, 0.5) = (-2, -2, 1) / 3; 256 = 1.0, brighter clamps
    const int64_t l = (-2 * n.x - 2 * n.y + n.z) * 256 / (3 * len) + 128;
    return uint16_t(l < 0 ? 0 : (l > 256 ? 256 : l));
}
} // namespace

void CMapBlock::CompLandLight(CLandObject *obj, int tileX, int tileY, int map)
{
    LightVec vec[3][3][4];
    for (int i = -1; i < 2; i++)
    {
        const int curX = tileX + i;
        for (int j = -1; j < 2; j++)
        {
            const int curY = tileY + j;
            const int64_t cz = GetLandZ(curX, curY, map);
            const int64_t lz = GetLandZ(curX, curY + 1, map);
            const int64_t rz = GetLandZ(curX + 1, curY, map);
            const int64_t bz = GetLandZ(curX + 1, curY + 1, map);
            LightVec *v = vec[i + 1][j + 1];
            if (cz == lz && cz == rz && cz == bz)
            {
                for (int k = 0; k < 4; k++)
                {
                    v[k] = { 0, 0, 4096 };
                }
                continue;
            }
            v[0] = LightCross({ -22, 22, (cz - rz) * 4 }, { -22, -22, (lz - cz) * 4 });
            v[1] = LightCross({ 22, 22, (rz - bz) * 4 }, { -22, 22, (cz - rz) * 4 });
            v[2] = LightCross({ 22, -22, (bz - lz) * 4 }, { 22, 22, (rz - bz) * 4 });
            v[3] = LightCross({ -22, -22, (lz - cz) * 4 }, { 22, -22, (bz - lz) * 4 });
        }
    }
    // corners in the GL normals' order: top, right, bottom, left
    obj->m_Light[0] = LightLevel(vec[0][0][2], vec[0][1][1], vec[1][0][3], vec[1][1][0]);
    obj->m_Light[1] = LightLevel(vec[1][0][2], vec[1][1][1], vec[2][0][3], vec[2][1][0]);
    obj->m_Light[2] = LightLevel(vec[1][1][2], vec[1][2][1], vec[2][1][3], vec[2][2][0]);
    obj->m_Light[3] = LightLevel(vec[0][1][2], vec[0][2][1], vec[1][1][3], vec[1][2][0]);
}
#endif

void CMapBlock::CreateLandTextureRect()
{
    int map = g_MapManager.GetActualMap();
    for (int x = 0; x < 8; x++)
    {
        for (int y = 0; y < 8; y++)
        {
            CLandObject *obj = GetLand((int)x, (int)y);
            if (obj != nullptr)
            {
                int tileX = obj->GetX();
                int tileY = obj->GetY();
                char tileZ1 = obj->GetZ();

                auto *spr = g_Game.ExecuteTexture(obj->Graphic);
                if (obj->IsStretched || spr == nullptr ||
                    !TestStretched(tileX, tileY, tileZ1, map, true))
                {
                    obj->IsStretched = false;
                    obj->MinZ = tileZ1;
                }
                else
                {
                    obj->IsStretched = true;
                    obj->UpdateZ(
                        GetLandZ(tileX, tileY + 1, map),
                        GetLandZ(tileX + 1, tileY + 1, map),
                        GetLandZ(tileX + 1, tileY, map));

#if defined(XUO_RENDER_COMPOSITING)
                    // the GL vertex normals below, in integers (on the A1222's
                    // e500v2 every FPU instruction traps: the double version
                    // cost ~3 ms a sloped tile), reduced to the GL shader's
                    // brightness: dot(n, normalize(-1, -1, 0.5)) + 0.5
                    CompLandLight(obj, tileX, tileY, map);
#else
                    // vertex normals for GL lighting
                    CVector vec[3][3][4];
                    for (int i = -1; i < 2; i++)
                    {
                        int curX = tileX + (int)i;
                        int curI = (int)i + 1;
                        for (int j = -1; j < 2; j++)
                        {
                            int curY = tileY + (int)j;
                            int curJ = (int)j + 1;
                            char currentZ = GetLandZ(curX, curY, map);
                            char leftZ = GetLandZ(curX, curY + 1, map);
                            char rightZ = GetLandZ(curX + 1, curY, map);
                            char bottomZ = GetLandZ(curX + 1, curY + 1, map);
                            if (currentZ == leftZ && currentZ == rightZ && currentZ == bottomZ)
                            {
                                for (int k = 0; k < 4; k++)
                                {
                                    vec[curI][curJ][k].Link(0.0, 0.0, 1.0);
                                }
                            }
                            else
                            {
                                vec[curI][curJ][0].Link(-22.0, 22.0, (currentZ - rightZ) * 4);
                                vec[curI][curJ][0].Merge(-22.0, -22.0, (leftZ - currentZ) * 4);
                                vec[curI][curJ][0].Normalize();

                                vec[curI][curJ][1].Link(22.0, 22.0, (rightZ - bottomZ) * 4);
                                vec[curI][curJ][1].Merge(-22.0, 22.0, (currentZ - rightZ) * 4);
                                vec[curI][curJ][1].Normalize();

                                vec[curI][curJ][2].Link(22.0, -22.0, (bottomZ - leftZ) * 4);
                                vec[curI][curJ][2].Merge(22.0, 22.0, (rightZ - bottomZ) * 4);
                                vec[curI][curJ][2].Normalize();

                                vec[curI][curJ][3].Link(-22.0, -22.0, (leftZ - currentZ) * 4);
                                vec[curI][curJ][3].Merge(22.0, -22.0, (bottomZ - leftZ) * 4);
                                vec[curI][curJ][3].Normalize();
                            }
                        }
                    }

                    int i = 1;
                    int j = 1;

                    obj->m_Normals[0].Link(vec[i - 1][j - 1][2]);
                    obj->m_Normals[0].Add(vec[i - 1][j][1]);
                    obj->m_Normals[0].Add(vec[i][j - 1][3]);
                    obj->m_Normals[0].Add(vec[i][j][0]);
                    obj->m_Normals[0].Normalize();

                    obj->m_Normals[1].Link(vec[i][j - 1][2]);
                    obj->m_Normals[1].Add(vec[i][j][1]);
                    obj->m_Normals[1].Add(vec[i + 1][j - 1][3]);
                    obj->m_Normals[1].Add(vec[i + 1][j][0]);
                    obj->m_Normals[1].Normalize();

                    obj->m_Normals[2].Link(vec[i][j][2]);
                    obj->m_Normals[2].Add(vec[i][j + 1][1]);
                    obj->m_Normals[2].Add(vec[i + 1][j][3]);
                    obj->m_Normals[2].Add(vec[i + 1][j + 1][0]);
                    obj->m_Normals[2].Normalize();

                    obj->m_Normals[3].Link(vec[i - 1][j][2]);
                    obj->m_Normals[3].Add(vec[i - 1][j + 1][1]);
                    obj->m_Normals[3].Add(vec[i][j][3]);
                    obj->m_Normals[3].Add(vec[i][j + 1][0]);
                    obj->m_Normals[3].Normalize();
#endif
                }
                AddRender(obj, (int)x, (int)y);
            }
        }
    }
}

bool CMapBlock::TestStretched(int x, int y, char z, int map, bool recurse)
{
    bool result = false;
    for (int i = -1; i < 2 && !result; i++)
    {
        for (int j = -1; j < 2 && !result; j++)
        {
            if (recurse)
            {
                result = TestStretched(x + (int)i, y + (int)j, z, map, false);
            }
            else
            {
                char testZ = GetLandZ(x + (int)i, y + (int)j, map);

                result = (testZ != z && testZ != (char)-125);
            }
        }
    }

    return result;
}

char CMapBlock::GetLandZ(int x, int y, int map)
{
    if (x < 0 || y < 0)
    {
        return -125;
    }

    CIndexMap *blockIndex = g_MapManager.GetIndex(map, x / 8, y / 8);
    if (blockIndex == nullptr || blockIndex->MapAddress == 0)
    {
        return -125;
    }

    int mX = x % 8;
    int mY = y % 8;

    #if defined(XUO_EMSC) || defined(XUO_AMIGAOS)
    const MAP_BLOCK *block = vfs_index_map_block(blockIndex);
    if (block == nullptr)
        return 0;
    return block->Cells[mY * 8 + mX].Z;
#else
    return ((MAP_BLOCK *)blockIndex->MapAddress)->Cells[mY * 8 + mX].Z;
#endif
}

CLandObject *CMapBlock::GetLand(int x, int y)
{
    CMapObject *obj = Block[x][y];
    while (obj != nullptr)
    {
        if (obj->IsLandObject())
        {
            break;
        }
        obj = (CMapObject *)obj->m_Next;
    }
    return (CLandObject *)obj;
}

void CMapBlock::AddRender(CRenderWorldObject *item, int x, int y)
{
    item->RemoveRender();
    int priorityZ = item->GetZ();
    if (item->IsLandObject())
    {
        if (((CLandObject *)item)->IsStretched)
        {
            priorityZ = ((CLandObject *)item)->AverageZ - 1;
        }
        else
        {
            priorityZ--;
        }
    }
    else if (item->IsStaticGroupObject())
    {
        if (item->IsGameObject())
        {
            //priorityZ++;
            if (((CGameObject *)item)->NPC || ((CGameObject *)item)->IsCorpse())
            {
                priorityZ++;
            }
            else
            {
                goto process_static;
            }
        }
        else if (
            item->IsMultiObject() &&
            ((((CMultiObject *)item)->State & CHMOF_GENERIC_INTERNAL) != 0))
        {
            priorityZ--;
        }
        else
        {
        process_static:
            if (item->IsBackground())
            {
                priorityZ--;
            }

            if (((CRenderStaticObject *)item)->GetStaticHeight() != 0u)
            {
                priorityZ++;
            }
        }
    }
    else if (item->IsEffectObject())
    {
        priorityZ += 2;
    }

    item->PriorityZ = priorityZ;
    CRenderWorldObject *obj = Block[x][y];
    if (obj == item)
    {
        if (obj->m_Prev != nullptr)
        {
            obj = (CRenderWorldObject *)obj->m_Prev;
        }
        else if (obj->m_Next != nullptr)
        {
            obj = (CRenderWorldObject *)obj->m_Next;
        }
        else
        {
            return;
        }
    }

    while (obj != nullptr && obj->m_PrevXY != nullptr)
    {
        obj = obj->m_PrevXY;
    }

    CRenderWorldObject *found = nullptr;
    CRenderWorldObject *start = obj;
    while (obj != nullptr)
    {
        int testPriorityZ = obj->PriorityZ;

        if (testPriorityZ > priorityZ ||
            (testPriorityZ == priorityZ && item->IsLandObject() && !obj->IsLandObject()))
        {
            break;
        }
        found = obj;
        obj = obj->m_NextXY;
    }

    if (found != nullptr)
    {
        item->m_PrevXY = found;
        CRenderWorldObject *next = found->m_NextXY;
        item->m_NextXY = next;
        found->m_NextXY = item;
        if (next != nullptr)
        {
            next->m_PrevXY = item;
        }
    }
    else if (start != nullptr)
    {
        item->m_NextXY = start;
        start->m_PrevXY = item;
        item->m_PrevXY = nullptr;
    }
}

CRenderWorldObject *CMapBlock::GetRender(int x, int y)
{
    CRenderWorldObject *obj = Block[x][y];
    while (obj != nullptr && obj->m_PrevXY != nullptr)
    {
        obj = obj->m_PrevXY;
    }
    return obj;
}

CMapObject *CMapBlock::AddObject(CMapObject *obj, int x, int y)
{
    if (Block[x][y] != nullptr)
    {
        CMapObject *item = Block[x][y];
        while (item != nullptr)
        {
            if (!item->IsLandObject() && item->GetZ() > obj->GetZ())
            {
                if (item->m_Prev != nullptr)
                {
                    item = (CMapObject *)item->m_Prev;
                    break;
                }

                m_Items = obj;
                obj->m_Prev = nullptr;
                obj->m_Next = item;
                item->m_Prev = obj;
                AddRender(obj, x, y);
                return obj;
            }
            if (item->m_Next == nullptr)
            {
                break;
            }
            item = (CMapObject *)item->m_Next;
        }
        assert(item != nullptr);
        CMapObject *next = (CMapObject *)item->m_Next;
        item->m_Next = obj;
        obj->m_Next = next;
        obj->m_Prev = item;
        if (next != nullptr)
        {
            next->m_Prev = obj;
        }
        AddRender(obj, x, y);
    }
    else
    {
        Block[x][y] = obj;
        obj->m_Next = nullptr;
        obj->m_Prev = nullptr;
        obj->m_NextXY = nullptr;
        obj->m_PrevXY = nullptr;
    }
    return obj;
}
