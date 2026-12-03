#include "CSX_Parser.h"

#include <algorithm>
#include <cassert>
#include <array>

#include "SDL3/SDL_surface.h"

#include "utils/TracyProfiler.h"
#include "utils/FileUtils.h"
#include "utils/IoUtils.h"

using namespace IoUtils;

union ColorData {
    uint32_t u32;
    struct {
        uint8_t b;
        uint8_t g;
        uint8_t r;
        uint8_t a;
    };
};

enum CsxCommand : uint8_t {
    kEscape = 107,
    kAlpha = 105,
    kFillColor = 106,
    kFillAlpha = 108
};

CSX_Parser::CSX_Parser(std::span<uint8_t> buffer) :
    m_buffer(buffer)
{

}

CSX_Parser::~CSX_Parser()
{
    if (m_metaInfo.pallete)
        SDL_DestroyPalette(m_metaInfo.pallete);
}

std::span<const uint32_t> reinterpretAsU32(std::span<const uint8_t> bytes) {
    assert(reinterpret_cast<uintptr_t>(bytes.data()) % alignof(uint32_t) == 0);
    assert(bytes.size_bytes() % sizeof(uint32_t) == 0);

    return std::span<const uint32_t>(reinterpret_cast<const uint32_t*>(bytes.data()),
                                     bytes.size_bytes() / sizeof(uint32_t));
}

SDL_Surface* CSX_Parser::parse(bool isBackgroundTransparent, std::string* error) {
    Tracy_ZoneScopedN("CSX_Parser::parse");

    if (!preParse(error))
        return nullptr;

    // Создаём SDL_Surface
    SDL_Surface* surface = SDL_CreateSurface(m_metaInfo.width, m_metaInfo.height, SDL_PIXELFORMAT_INDEX8);
    if (!surface) {
        if (error)
            *error = SDL_GetError();
        return nullptr;
    }

    const bool needFillColor = (m_metaInfo.fillColorIndex != 0);
    if (!parseLinesToSurface(surface, needFillColor, 0, m_metaInfo.height, isBackgroundTransparent, error)) {
        SDL_DestroySurface(surface);
        return nullptr;
    }

    return surface;
}

bool CSX_Parser::preParse(std::string* error)
{
    assert(!m_metaInfo.pallete);

    size_t offset = 0;
    m_metaInfo.colorCount = readUInt32(m_buffer, offset); // Читаем количество цветов в палитре
    assert(m_metaInfo.colorCount > 0);

    ColorData fillColor;
    fillColor.u32 = readUInt32(m_buffer, offset);

    // Читаем палитру цветов
    std::array<SDL_Color, CsxMetaInfo::kMaxColors> palleteColors;
    for (int i = 0; i < m_metaInfo.colorCount; i++) {
        ColorData color;
        color.u32 = readUInt32(m_buffer, offset);

        if (fillColor.u32 == color.u32) {
            m_metaInfo.fillColorIndex = i;
            color.a = 0;
        } else {
            color.a = 255;
        }

        palleteColors[i].r = color.r;
        palleteColors[i].g = color.g;
        palleteColors[i].b = color.b;
        palleteColors[i].a = color.a;
    }

    // Читаем размеры изображения
    m_metaInfo.width = readUInt32(m_buffer, offset);
    m_metaInfo.height = readUInt32(m_buffer, offset);

    // read relative line offsets
    uint32_t lineOffsetSize = (m_metaInfo.height + 1) * sizeof(uint32_t);
    m_metaInfo.lineOffsets = reinterpretAsU32(m_buffer.subspan(offset, lineOffsetSize));
    offset += lineOffsetSize;

    // Читаем данные пикселей
    m_metaInfo.bytes = m_buffer.subspan(offset, m_metaInfo.lineOffsets[m_metaInfo.height]);

    // Добавляем заполняющий цвет в палитру
    if (m_metaInfo.fillColorIndex == -1) {
        // Если есть свободное место в палитре
        if (m_metaInfo.colorCount < CsxMetaInfo::kMaxColors) {
            palleteColors[m_metaInfo.colorCount].r = fillColor.r;
            palleteColors[m_metaInfo.colorCount].g = fillColor.g;
            palleteColors[m_metaInfo.colorCount].b = fillColor.b;
            palleteColors[m_metaInfo.colorCount].a = 0;
            m_metaInfo.fillColorIndex = m_metaInfo.colorCount;
            ++m_metaInfo.colorCount;
        } else {
            // Если места нет - анализируем изображение. Если цвет в палитре не используется перезапишем его
            std::array<size_t, CsxMetaInfo::kMaxColors> frequency = {};
            for (uint8_t b : m_metaInfo.bytes) {
                ++frequency[b];
            }

            int firstUnusedIndex = -1;
            for (int i = 0; i < CsxMetaInfo::kMaxColors; ++i) {
                if (frequency[i] == 0) {
                    firstUnusedIndex = i;
                    break;
                }
            }

            // При проверке всех csx таких случаев не было
            if (firstUnusedIndex == -1) {
                if (error)
                    *error = "Can't use fillColor value, because pallete is full";
                return false;
            }

            palleteColors[firstUnusedIndex].r = fillColor.r;
            palleteColors[firstUnusedIndex].g = fillColor.g;
            palleteColors[firstUnusedIndex].b = fillColor.b;
            palleteColors[firstUnusedIndex].a = 0;
            m_metaInfo.fillColorIndex = firstUnusedIndex;
        }
    }

    // Создаём палитру
    m_metaInfo.pallete = SDL_CreatePalette(m_metaInfo.colorCount);
    SDL_SetPaletteColors(m_metaInfo.pallete, palleteColors.data(), 0, m_metaInfo.colorCount);

    return true;
}

bool CSX_Parser::parseLinesToSurface(SDL_Surface* inOutSurface, bool needFillColor, int lineIndexStart, int lineCount, bool isBackgroundTransparent, std::string* error)
{
    // Заливка цветом
    if (needFillColor)
        SDL_FillSurfaceRect(inOutSurface, NULL, m_metaInfo.fillColorIndex);

    // Прикрепляем палитру
    SDL_SetSurfacePalette(inOutSurface, m_metaInfo.pallete);

    // Устанавливаем прозрачный цвет
    if (isBackgroundTransparent) {
        SDL_SetSurfaceColorKey(inOutSurface, true, m_metaInfo.fillColorIndex);
    }

    // Декодируем изображение
    std::span<uint8_t> pixels((uint8_t*)inOutSurface->pixels, inOutSurface->pitch * lineCount);
    #pragma omp parallel for
    for (int y = lineIndexStart; y < lineIndexStart + lineCount; y++) {
        size_t byteIndex = m_metaInfo.lineOffsets[y];
        size_t pixelIndex = (y - lineIndexStart) * inOutSurface->pitch;
        size_t byteCount = m_metaInfo.lineOffsets[y + 1] - m_metaInfo.lineOffsets[y];
        decodeLine(m_metaInfo.bytes, byteIndex, pixels, pixelIndex, byteCount);
    }

    return true;
}

void CSX_Parser::decodeLine(std::span<const uint8_t> bytes, size_t byteIndex, std::span<uint8_t> pixels, size_t pixelIndex, size_t byteCount) {
    while (byteCount > 0) {
        uint8_t x = bytes[byteIndex];
        byteIndex++;
        byteCount--;

        switch (x) {
            case 107: { // [0x6B] Экранирование. Следующий байт - обычный цвет (для интерпретации 0x6B, 0x69, 0x6A, 0x6C как цвет, а не как команды)
                pixels[pixelIndex] = bytes[byteIndex];
                byteIndex++;
                byteCount--;
                pixelIndex++;
                break;
            }
            case 105: { // [0x69] Прозрачный пиксель
                pixelIndex++;
                break;
            }
            case 106: { // [0x6A] Заполненный цвет
                auto runLength = bytes[byteIndex + 1];
                uint8_t colorIndex = bytes[byteIndex];
                std::fill_n(pixels.begin() + pixelIndex, runLength, colorIndex);
                byteCount -= 2;
                byteIndex += 2;
                pixelIndex += runLength;
                break;
            }
            case 108: { // [0x6C] Заполнение прозрачным
                auto runLength = bytes[byteIndex];
                byteIndex++;
                byteCount--;
                pixelIndex += runLength;
                break;
            }
            default: { // Обычный цвет
                pixels[pixelIndex] = x;
                pixelIndex++;
                break;
            }
        }
    }
}

const CsxMetaInfo& CSX_Parser::metaInfo() const {
    return m_metaInfo;
}

bool CSX_Parser::save(std::string_view path, SDL_Surface* surface, std::string* error) {
    Tracy_ZoneScoped;
    if (surface->format != SDL_PIXELFORMAT_INDEX8) {
        if (error)
            *error = "Unsupport pixel format. (Only index palette supported)";
        return false;
    }

    SDL_Palette* palette = SDL_GetSurfacePalette(surface);
    assert(palette->ncolors >= 1);
    assert(surface->w >= 2);
    assert(surface->h >= 2);

    std::vector<uint8_t> saveData;
    saveData.reserve(1024); // 1KB

    writeUInt32(saveData, palette->ncolors);

    // Первый цвет в палитре будет цветом заливки
    ColorData fillColor;
    const uint8_t FILL_COLOR_INDEX = 0;
    fillColor.r = palette->colors[FILL_COLOR_INDEX].r;
    fillColor.g = palette->colors[FILL_COLOR_INDEX].g;
    fillColor.b = palette->colors[FILL_COLOR_INDEX].b;
    fillColor.a = palette->colors[FILL_COLOR_INDEX].a;
    writeUInt32(saveData, fillColor.u32);

    for (int i = 0; i < palette->ncolors; ++i) {
        ColorData color;
        color.r = palette->colors[i].r;
        color.g = palette->colors[i].g;
        color.b = palette->colors[i].b;
        color.a = palette->colors[i].a;
        writeUInt32(saveData, color.u32);
    }

    writeUInt32(saveData, surface->w);
    writeUInt32(saveData, surface->h);

    auto lineOffsetsBegin = std::distance(saveData.begin(), saveData.end());
    saveData.insert(saveData.end(), (surface->h + 1) * 4, 0); // Подготовим память для lineOffsets

    // Формируем данные с компрессией
    std::vector<uint8_t> line;
    line.reserve(surface->w * 2);

    uint32_t lineOffset = 0;
    for (int y = 0; y < surface->h; ++y) {
        line.clear();
        const uint8_t* row = static_cast<const uint8_t*>(surface->pixels) + y * surface->pitch;

        auto flushLine = [&line](uint16_t lastColor, uint16_t rle) {
            if (rle == 1) {
                switch (lastColor) {
                    case kEscape:
                    case kAlpha:
                    case kFillColor:
                    case kFillAlpha: {
                        line.push_back(kEscape);
                        line.push_back(lastColor);
                        break;
                    }
                    case FILL_COLOR_INDEX: {
                        line.push_back(kAlpha);
                        break;
                    }
                    default: {
                        line.push_back(lastColor);
                        break;
                    }
                }
            } else {
                switch (lastColor) {
                    case FILL_COLOR_INDEX: {
                        line.push_back(kFillAlpha);
                        line.push_back(rle);
                        break;
                    }
                    default: {
                        line.push_back(kFillColor);
                        line.push_back(lastColor);
                        line.push_back(rle);
                        break;
                    }
                }
            }
        };

        uint16_t rle = 1;
        uint16_t lastColor = row[0];
        for (int x = 1; x < surface->w; ++x) {
            uint8_t color = row[x];
            if (color == lastColor && rle < 255) {
                ++rle;
            } else {
                flushLine(lastColor, rle);
                lastColor = color;
                rle = 1;
            }
        }
        flushLine(lastColor, rle);

        size_t offset = lineOffsetsBegin + (y * sizeof(uint32_t));
        std::memcpy(saveData.data() + offset, &lineOffset, sizeof(uint32_t));
        saveData.insert(saveData.end(), line.cbegin(), line.cend());

        lineOffset += line.size();
    }

    size_t offset = lineOffsetsBegin + (surface->h * sizeof(uint32_t));
    std::memcpy(saveData.data() + offset, &lineOffset, sizeof(uint32_t));

    return FileUtils::saveFile(path, saveData, error);
}
