// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016 Hotride

#pragma once

#include <stdint.h>
#include <vector> // FIXME

// UO data files are little-endian and are read by casting mapped memory to
// these structs. le_t keeps the file's byte order in storage and converts on
// access, so the same struct casts work on big-endian hosts.
template <typename T>
struct le_t
{
    T raw;

    le_t() = default;
    constexpr le_t(T v)
        : raw(swap(v))
    {
    }
    constexpr operator T() const { return swap(raw); }
    le_t &operator=(T v)
    {
        raw = swap(v);
        return *this;
    }

    static constexpr T swap(T v)
    {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        if (sizeof(T) == 2)
            return (T)__builtin_bswap16((uint16_t)v);
        if (sizeof(T) == 4)
            return (T)__builtin_bswap32((uint32_t)v);
        if (sizeof(T) == 8)
            return (T)__builtin_bswap64((uint64_t)v);
#endif
        return v;
    }
};
typedef le_t<uint16_t> le_u16;
typedef le_t<int16_t> le_i16;
typedef le_t<uint32_t> le_u32;
typedef le_t<int32_t> le_i32;
typedef le_t<uint64_t> le_u64;

// References:
// https://uo.stratics.com/heptazane/fileformats.shtml

#pragma pack(push, 1)

// was ANIMATION_DIMENSIONS
struct AnimationFrameInfo
{
    //  uint16_t Palette[512];
    le_i16 CenterX = 0;
    le_i16 CenterY = 0;
    le_i16 Width = 0;
    le_i16 Height = 0;
};
static_assert(sizeof(AnimationFrameInfo) == 8, "Invalid Animation Frame Info size");

struct AnimationState
{
    uint16_t Graphic = 0;
    uint8_t Group = 0;
    uint8_t Direction = 0;
};
static_assert(sizeof(AnimationState) == sizeof(uint32_t), "Invalid AnimationState size");

struct VERDATA_HEADER
{
    le_u32 FileID;
    le_u32 BlockID;
    le_u32 Position;
    le_u32 Size;
    le_u32 GumpData;
};
static_assert(sizeof(VERDATA_HEADER) == 20, "Invalid VERDATA_HEADER size");

struct IdxImageData
{
    le_u16 Height;
    le_u16 Width;
};
struct IdxSoundData
{
    le_u16 Index;
    le_u16 Reserved;
};

// clang-format off
// difference between format versions on unions
struct IndexBlock
{
    le_u32 Position;
    le_u32 Size;
    union
    {
        IdxImageData GumpData;
        IdxImageData LightData;
        IdxSoundData SoundData;
        le_u32 Unknown; // Map, Sta, Multi, Skills, Art, Anim, Texture
    };
};
// clang-format on
static_assert(sizeof(IndexBlock) == 12, "Invalid IndexBlock size");

typedef IndexBlock GumpIdxBlock;
typedef IndexBlock LightIdxBlock;
typedef IndexBlock SoundIdxBlock;
typedef IndexBlock TexIdxBlock;
typedef IndexBlock AnimIdxBlock;
typedef IndexBlock ArtIdxBlock;
typedef IndexBlock SkillIdxBlock;
typedef IndexBlock MultiIdxBlock;
typedef IndexBlock StaIdxBlock;

struct MAP_CELLS
{
    le_u16 TileID;
    char Z;
};
static_assert(sizeof(MAP_CELLS) == 3, "Invalid MAP_CELLS size");

struct MAP_BLOCK
{
    le_u32 Header;
    MAP_CELLS Cells[64];
};
static_assert(sizeof(MAP_BLOCK) == 196, "Invalid MAP_BLOCK size");

struct RADAR_MAP_CELLS
{
    le_u16 Graphic;
    le_u16 Hue;
    char Z;
    char IsLand;
};
static_assert(sizeof(RADAR_MAP_CELLS) == 6, "Invalid RADAR_MAP_CELLS size");

struct RADAR_MAP_BLOCK
{
    RADAR_MAP_CELLS Cells[8][8];
};
static_assert(sizeof(RADAR_MAP_BLOCK) == 384, "Invalid RADAR_MAP_BLOCK size");

struct STATICS_BLOCK
{
    le_u16 Color;
    uint8_t X;
    uint8_t Y;
    char Z;
    le_u16 Hue;
};
static_assert(sizeof(STATICS_BLOCK) == 7, "Invalid STATICS_BLOCK size");

struct MulLandTile1
{
    le_u32 Flags;
    le_u16 TexID;
    char Name[20];
};
static_assert(sizeof(MulLandTile1) == 26, "Invalid MulLandTile1 (<7.0.9) size");

struct MulLandTileGroup1
{
    le_u32 Header;
    MulLandTile1 Tiles[32];
};
static_assert(sizeof(MulLandTileGroup1) == 836, "Invalid MulLandTileGroup1 (<7.0.9) size");

struct MulStaticTile1
{
    le_u32 Flags;
    uint8_t Weight;
    uint8_t Layer;
    le_u32 Count;
    le_u16 AnimID;
    le_u16 Hue;
    le_u16 LightIndex;
    uint8_t Height;
    char Name[20];
};
static_assert(sizeof(MulStaticTile1) == 37, "Invalid MulStaticTile1 (<7.0.9) size");

struct MulStaticTileGroup1
{
    le_u32 Header;
    MulStaticTile1 Tiles[32];
};
static_assert(sizeof(MulStaticTileGroup1) == 1188, "Invalid MulStaticTileGroup1 (<7.0.9) size");

struct MulLandTile2
{
    le_u64 Flags;
    le_u16 TexID;
    char Name[20];
};
static_assert(sizeof(MulLandTile2) == 30, "Invalid MulLandTile2 (>=7.0.9) size");

struct MulLandTileGroup2
{
    le_u32 Header;
    MulLandTile2 Tiles[32];
};
static_assert(sizeof(MulLandTileGroup2) == 964, "Invalid MulLandTileGroup2 (>=7.0.9) size");

struct MulStaticTile2
{
    le_u64 Flags;
    uint8_t Weight;
    uint8_t Layer;
    le_u32 Count;
    le_u16 AnimID;
    le_u16 Hue;
    le_u16 LightIndex;
    uint8_t Height;
    char Name[20];
};
static_assert(sizeof(MulStaticTile2) == 41, "Invalid MulStaticTile2 (>=7.0.9) size");

struct MulStaticTileGroup2
{
    le_u32 Header; // TODO: Check what this and other headers are (crc32?)
    MulStaticTile2 Tiles[32];
};
static_assert(sizeof(MulStaticTileGroup2) == 1316, "Invalid MulStaticTileGroup2 (>=7.0.9) size");

// Runtime layout of the tiledata tables g_Data.m_Land / g_Data.m_Static: every
// record is held in the 64-bit (>=7.0.9) shape, whatever the source file. The
// <7.0.9 mul stores the same fields with 4-byte flags (MulLandTile1 /
// MulStaticTile1, 26/37 bytes) and the loader widens those on load - a table
// whose record stride followed the client version silently shifted every field
// after Flags for old installs.
struct MulLandTile
{
    uint64_t Flags;
    uint16_t TexID;
    char Name[20];
};
static_assert(sizeof(MulLandTile) == sizeof(MulLandTile2), "Invalid MulLandTile runtime size");

struct MulStaticTile
{
    uint64_t Flags;
    uint8_t Weight;
    uint8_t Layer;
    uint32_t Count;
    uint16_t AnimID;
    uint16_t Hue;
    uint16_t LightIndex;
    uint8_t Height;
    char Name[20];
};
static_assert(sizeof(MulStaticTile) == sizeof(MulStaticTile2), "Invalid MulStaticTile runtime size");

struct MULTI_BLOCK
{
    le_u16 ID;
    le_i16 X;
    le_i16 Y;
    le_i16 Z;
    le_u32 Flags;
};
static_assert(sizeof(MULTI_BLOCK) == 12, "Invalid MULTI_BLOCK size");

struct MULTI_BLOCK_NEW
{
    le_u16 ID;
    le_i16 X;
    le_i16 Y;
    le_i16 Z;
    le_u32 Flags;
    le_i32 Unknown;
};
static_assert(sizeof(MULTI_BLOCK_NEW) == 16, "Invalid MULTI_BLOCK_NEW size");

struct HUES_BLOCK
{
    le_u16 ColorTable[32];
    le_u16 TableStart;
    le_u16 TableEnd;
    char Name[20];
};
static_assert(sizeof(HUES_BLOCK) == 88, "Invalid HUES_BLOCK size");

struct HUES_GROUP
{
    le_u32 Header;
    HUES_BLOCK Entries[8];
};
static_assert(sizeof(HUES_GROUP) == 708, "Invalid HUES_GROUP size");

struct VERDATA_HUES_BLOCK
{
    le_u16 ColorTable[32];
    le_u16 TableStart;
    le_u16 TableEnd;
    char Name[20];
    le_u16 Unk[32];
};
static_assert(sizeof(VERDATA_HUES_BLOCK) == 152, "Invalid VERDATA_HUES_BLOCK size");

struct VERDATA_HUES_GROUP
{
    le_u32 Header;
    VERDATA_HUES_BLOCK Entries[8];
};
static_assert(sizeof(VERDATA_HUES_GROUP) == 1220, "Invalid VERDATA_HUES_GROUP size");

struct GUMP_BLOCK
{
    le_u16 Value;
    le_u16 Run;
};
static_assert(sizeof(GUMP_BLOCK) == 4, "Invalid GUMP_BLOCK size");

/*
struct SKILLS_BLOCK
{
    uint8_t Button;
    char *SkillName;
};
static_assert(sizeof(SKILLS_BLOCK) == 0, "Invalid SKILLS_BLOCK size");
*/
/*
struct BODYCONV_DATA
{
    le_i16 Anim2;
    le_i16 Anim3;
    le_i16 Anim4;
    le_i16 Anim5;

    void Reset()
    {
        Anim2 = -1;
        Anim3 = -1;
        Anim4 = -1;
        Anim5 = -1;
    }
};
static_assert(sizeof(BODYCONV_DATA) == 0, "Invalid BODYCONV_DATA size");
*/
struct ANIM_DATA
{
    char FrameData[64];
    uint8_t Unknown;
    uint8_t FrameCount;
    uint8_t FrameInterval;
    uint8_t FrameStart;
};
static_assert(sizeof(ANIM_DATA) == 68, "Invalid ANIM_DATA size");
/*
struct PALETTE_BLOCK
{
    uint8_t R;
    uint8_t G;
    uint8_t B;
};
static_assert(sizeof(PALETTE_BLOCK) == 0, "Invalid PALETTE_BLOCK size");
*/
#ifndef XUOASSISTANT_LIBRARY

struct FONT_HEADER
{
    uint8_t Width;
    uint8_t Height;
    uint8_t Unknown;
};
static_assert(sizeof(FONT_HEADER) == 3, "Invalid FONT_HEADER size");

struct FONT_CHARACTER
{
    uint8_t Width;
    uint8_t Height;
    uint8_t Unknown;
};
static_assert(sizeof(FONT_CHARACTER) == 3, "Invalid FONT_CHARACTER size");

struct FONT_CHARACTER_DATA
{
    uint8_t Width;
    uint8_t Height;
    std::vector<uint16_t> Data; // FIXME
};
//static_assert(sizeof(FONT_CHARACTER_DATA) == 0, "Invalid FONT_CHARACTER_DATA size");

struct FONT_DATA
{
    uint8_t Header;
    FONT_CHARACTER_DATA Chars[224];
};
//static_assert(sizeof(FONT_DATA) == 0, "Invalid FONT_DATA size");

/*
struct FONT_OBJECT
{
    uint8_t Width;
    uint8_t Height;
    le_u32 Texture; // GLuint
    uint8_t *Data;
};
static_assert(sizeof(FONT_OBJECT) == 14, "Invalid FONT_OBJECT size");

struct UNICODE_FONT_DATA
{
    uint8_t OffsetX;
    uint8_t OffsetY;
    uint8_t Width;
    uint8_t Height;
};
static_assert(sizeof(UNICODE_FONT_DATA) == 4, "Invalid UNICODE_FONT_DATA size");
*/

struct SOUND_BLOCK
{
    char Name[16];
    le_u32 Unknown1;
    le_u32 Unknown2;
    le_u32 Unknown3;
    le_u32 Unknown4;
    //Data;
};
static_assert(sizeof(SOUND_BLOCK) == 32, "Invalid SOUND_BLOCK size");

#endif // XUOASSISTANT_LIBRARY

#pragma pack(pop)
