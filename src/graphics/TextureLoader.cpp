#include "TextureLoader.h"

#include <memory>

#include "stb_image_ext.h"

#include "parsers/CSX_Parser.h"
#include "Texture.h"

#include "utils/TracyProfiler.h"
#include "utils/StringUtils.h"
#include "utils/FileUtils.h"
#include "utils/DebugLog.h"

bool TextureLoader::loadTextureFromFile(std::string_view fileName, SDL_Renderer* renderer, Texture& outTexture, std::string* error)
{
    Tracy_ZoneScoped;
    std::vector<uint8_t> fileData = FileUtils::loadFile(fileName, error);
    if (fileData.empty())
        return false;

    return loadTextureFromMemory(fileData, renderer, outTexture, error);
}

bool TextureLoader::loadTextureFromMemory(std::span<const uint8_t> memory, SDL_Renderer* renderer, Texture& outTexture, std::string* error)
{
    Tracy_ZoneScoped;
    bool have16BitSupport = false;
    SDL_PropertiesID props = SDL_GetRendererProperties(renderer);
    const SDL_PixelFormat* formats = (const SDL_PixelFormat*)SDL_GetPointerProperty(props, SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, NULL);
    if (formats) {
        int i = 0;
        while (formats[i] != SDL_PIXELFORMAT_UNKNOWN) {
            if (formats[i] == SDL_PIXELFORMAT_RGB565) {
                have16BitSupport = true;
                break;
            }
            ++i;
        }
    }

    int imageWidth = 0;
    int imageHeight = 0;
    using StbiLoadFromMemoryFn = stbi_uc* (*)(stbi_uc const*, int, int*, int*, int*, int);
    StbiLoadFromMemoryFn loadFunc = have16BitSupport ? stbi_load_rgb565_from_memory
                                                     : stbi_load_from_memory;

    Tracy_ZoneStartN("stbImageLoad");
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> imageDataPtr = {
        loadFunc((const stbi_uc*)memory.data(), (int)memory.size(), &imageWidth, &imageHeight, NULL, 4),
        stbi_image_free
    };
    Tracy_ZoneEnd();

    if (!imageDataPtr) {
        if (error)
            *error = std::string(stbi_failure_reason());
        return false;
    }

    Texture texture = Texture::create(renderer,
                                      have16BitSupport ? SDL_PIXELFORMAT_RGB565
                                                       : SDL_PIXELFORMAT_RGBA32,
                                      SDL_TEXTUREACCESS_STATIC,
                                      imageWidth,
                                      imageHeight,
                                      error);
    if (!texture) {
        return false;
    }

    if (!texture.updatePixels(imageDataPtr.get(), nullptr, error)) {
        return false;
    }

    setTextureModes(texture);
    outTexture = std::move(texture);
    return true;
}

bool TextureLoader::loadTextureFromCsxFile(std::string_view fileName, SDL_Renderer* renderer, Texture& outTexture, std::string* error)
{
    Tracy_ZoneScoped;
    std::vector<uint8_t> fileData = FileUtils::loadFile(fileName, error);
    if (fileData.empty())
        return false;

    CSX_Parser csxParser(fileData);
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfacePtr = {
        csxParser.parse(false, error),
        SDL_DestroySurface
    };

    if (!surfacePtr)
        return false;

    Texture texture = Texture::createFromSurface(renderer, surfacePtr.get(), error);
    if (!texture)
        return false;

    //SDL_SetTexturePalette(texture.get(), csxParser.metaInfo().pallete);
    setTextureModes(texture);
    outTexture = std::move(texture);

    return true;
}


bool TextureLoader::loadTexturesFromCsxFile(std::string_view fileName, SDL_Renderer* renderer, std::vector<Texture>& outTextures, std::string* error)
{
    Tracy_ZoneScoped;
    SDL_PropertiesID props = SDL_GetRendererProperties(renderer);
    int maxTextureSize = SDL_GetNumberProperty(props, SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 0);
    return loadAnimationFromCsxFile(fileName, IntParam::kHeight, maxTextureSize, true, renderer, outTextures, error);
}

bool TextureLoader::saveCsxAsBmpFile(std::string_view fileNameCsx, std::string_view fileNameBmp, SDL_Renderer* renderer, std::string* error)
{
    Tracy_ZoneScoped;

    std::vector<uint8_t> fileData = FileUtils::loadFile(fileNameCsx, error);
    if (fileData.empty())
        return false;

    CSX_Parser csxParser(fileData);
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfacePtr = {
        csxParser.parse(false, error),
        SDL_DestroySurface
    };

    if (!surfacePtr)
        return false;

    bool isOk = SDL_SaveBMP(surfacePtr.get(), fileNameBmp.data());
    if (!isOk) {
        if (error)
            *error = SDL_GetError();
        return false;
    }

    return true;
}

bool TextureLoader::loadHeightAnimationFromCsxFile(std::string_view fileName, int height, SDL_Renderer* renderer, std::vector<Texture>& outTextures, std::string* error)
{
    Tracy_ZoneScoped;
    return loadAnimationFromCsxFile(fileName, IntParam::kHeight, height, false, renderer, outTextures, error);
}

bool TextureLoader::loadCountAnimationFromFile(std::string_view fileName, std::optional<std::string_view> alphaFileName, int count, SDL_Renderer* renderer, std::vector<Texture>& outTextures, const SDL_Color* transparentColor, std::string* error)
{
    if (alphaFileName) {
        if (fileName.ends_with(".bmp")) {
            return TextureLoader::loadCountAnimationWithAlphaFromBmpFile(fileName, alphaFileName.value(), count, renderer, outTextures, error);
        }
    } else {
        if (fileName.ends_with(".csx")) {
            return TextureLoader::loadCountAnimationFromCsxFile(fileName, count, renderer, outTextures, error);
        } else if (fileName.ends_with(".bmp")) {
            return TextureLoader::loadCountAnimationFromBmpFile(fileName, count, renderer, outTextures, transparentColor, error);
        }
    }

    if (error)
        *error = "Format unsupported!";
    return false;
}

bool TextureLoader::loadCountAnimationFromCsxFile(std::string_view fileName, int count, SDL_Renderer* renderer, std::vector<Texture>& outTextures, std::string* error)
{
    Tracy_ZoneScoped;
    return loadAnimationFromCsxFile(fileName, IntParam::kCount, count, false, renderer, outTextures, error);
}

bool TextureLoader::loadCountAnimationFromBmpFile(std::string_view fileName, int count, SDL_Renderer* renderer, std::vector<Texture>& outTextures, const SDL_Color* transparentColor, std::string* error) {
    Tracy_ZoneScoped;

    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfacePtr = {
        SDL_LoadBMP(fileName.data()),
        SDL_DestroySurface
    };

    if (!surfacePtr) {
        if (error)
            *error = SDL_GetError();
        return false;
    }

    int fullHeight = surfacePtr->h;
    int frameHeight = fullHeight / count;
    if (fullHeight % count != 0) {
        LogFmt("Warning in {}: (bmpHeight % framesCount != 0) [bmpHeight: {}, framesCount: {}, frameHeight: {}]",
               StringUtils::filename(fileName), fullHeight, count, frameHeight);
    }

    if (transparentColor) {
        Uint32 key = SDL_MapRGB(SDL_GetPixelFormatDetails(surfacePtr->format), SDL_GetSurfacePalette(surfacePtr.get()), transparentColor->r, transparentColor->g, transparentColor->b);
        SDL_SetSurfaceColorKey(surfacePtr.get(), true, key);
    }

    if (count == 1) {
        Texture texture = Texture::createFromSurface(renderer, surfacePtr.get(), error);
        if (!texture)
            return false;

        setTextureModes(texture);
        outTextures.push_back(std::move(texture));
        return true;
    }

    int yOffset = 0;
    for (int i = 0; i < count; ++i) {
        SDL_Rect srcRect(0, yOffset, surfacePtr->w, frameHeight);

        std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> subSurfacePtr = {
            SDL_CreateSurface(srcRect.w, srcRect.h, surfacePtr->format),
            SDL_DestroySurface
        };
        if (!subSurfacePtr) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        SDL_SetSurfacePalette(subSurfacePtr.get(), SDL_GetSurfacePalette(surfacePtr.get()));

        // Восстановим прозрачность
        if (SDL_SurfaceHasColorKey(surfacePtr.get())) {
            Uint32 key = 0;
            SDL_GetSurfaceColorKey(surfacePtr.get(), &key);
            SDL_SetSurfaceColorKey(subSurfacePtr.get(), true, key);
            SDL_FillSurfaceRect(subSurfacePtr.get(), NULL, key);
        }

        if (!SDL_BlitSurface(surfacePtr.get(), &srcRect, subSurfacePtr.get(), NULL)) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        Texture texture = Texture::createFromSurface(renderer, subSurfacePtr.get(), error);
        if (!texture)
            return false;

        setTextureModes(texture);
        outTextures.push_back(std::move(texture));
        yOffset += frameHeight;
    }
    return true;
}

bool TextureLoader::loadCountAnimationWithAlphaFromBmpFile(std::string_view fileName, std::string_view alphaFileName, int count, SDL_Renderer* renderer, std::vector<Texture>& outTextures, std::string* error) {
    Tracy_ZoneScoped;

    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfacePtr = {
        SDL_LoadBMP(fileName.data()),
        SDL_DestroySurface
    };

    if (!surfacePtr) {
        if (error)
            *error = SDL_GetError();
        return false;
    }

    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfaceAlphaPtr = {
        SDL_LoadBMP(alphaFileName.data()),
        SDL_DestroySurface
    };

    if (!surfaceAlphaPtr) {
        if (error)
            *error = SDL_GetError();
        return false;
    }

    assert(surfacePtr->w == surfaceAlphaPtr->w);
    assert(surfacePtr->h == surfaceAlphaPtr->h);

    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> combineSurfacePtr = {
        SDL_CreateSurface(surfacePtr->w, surfacePtr->h, SDL_PIXELFORMAT_RGBA32),
        SDL_DestroySurface
    };

    if (!combineSurfacePtr) {
        if (error)
            *error = SDL_GetError();
        return false;
    }

    if (combineSurfacePtr) {
        SDL_Palette* colorPalette = SDL_GetSurfacePalette(surfacePtr.get());
        // Если прозрачность хранится в палитре альфы, а не в самом индексе
        // SDL_Palette* alphaPalette = SDL_GetSurfacePalette(surfaceAlphaPtr);

        const int w = surfacePtr->w;
        const int h = surfacePtr->h;

        const auto* srcPixels   = static_cast<const Uint8*>(surfacePtr->pixels);
        const auto* alphaPixels = static_cast<const Uint8*>(surfaceAlphaPtr->pixels);
        auto* dstPixels         = static_cast<Uint8*>(combineSurfacePtr->pixels);

        for (int y = 0; y < h; ++y) {
            const Uint8* srcRow   = srcPixels + y * surfacePtr->pitch;
            const Uint8* alphaRow = alphaPixels + y * surfaceAlphaPtr->pitch;
            auto* dstRow          = reinterpret_cast<Uint32*>(dstPixels + y * combineSurfacePtr->pitch);

            for (int x = 0; x < w; ++x) {
                Uint8 colorIdx = srcRow[x];
                Uint8 alphaVal = alphaRow[x];
                // Если прозрачность в палитре альфы
                // Uint8 alphaVal = (alphaPalette && alphaRow[x] < alphaPalette->ncolors) ? alphaPalette->colors[alphaRow[x]].r : alphaRow[x];

                SDL_Color c = {0, 0, 0, 255};
                if (colorPalette && colorIdx < colorPalette->ncolors) {
                    c = colorPalette->colors[colorIdx];
                }

                dstRow[x] = SDL_MapSurfaceRGBA(combineSurfacePtr.get(), c.r, c.g, c.b, alphaVal);
            }
        }
    }

    int fullHeight = combineSurfacePtr->h;
    int frameHeight = fullHeight / count;
    if (fullHeight % count != 0) {
        LogFmt("Warning in {}: (bmpHeight % framesCount != 0) [bmpHeight: {}, framesCount: {}, frameHeight: {}]",
               StringUtils::filename(fileName), fullHeight, count, frameHeight);
    }

    if (count == 1) {
        Texture texture = Texture::createFromSurface(renderer, combineSurfacePtr.get(), error);
        if (!texture)
            return false;

        setTextureModes(texture);
        outTextures.push_back(std::move(texture));
        return true;
    }

    int yOffset = 0;
    for (int i = 0; i < count; ++i) {
        SDL_Rect srcRect(0, yOffset, combineSurfacePtr->w, frameHeight);

        std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> subSurfacePtr = {
            SDL_CreateSurface(srcRect.w, srcRect.h, combineSurfacePtr->format),
            SDL_DestroySurface
        };
        if (!subSurfacePtr) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        if (!SDL_BlitSurface(combineSurfacePtr.get(), &srcRect, subSurfacePtr.get(), NULL)) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        Texture texture = Texture::createFromSurface(renderer, subSurfacePtr.get(), error);
        if (!texture)
            return false;

        setTextureModes(texture);
        outTextures.push_back(std::move(texture));
        yOffset += frameHeight;
    }
    return true;
}

bool TextureLoader::loadAnimationFromCsxFile(std::string_view fileName,
                                             IntParam type, int param,
                                             bool keepPartialFrame,
                                             SDL_Renderer* renderer,
                                             std::vector<Texture>& outTextures,
                                             std::string* error)
{
    Tracy_ZoneScoped;
    if (param <= 0) {
        if (error)
            *error = "Invalid param: must be > 0";
        return false;
    }

    std::vector<uint8_t> fileData = FileUtils::loadFile(fileName, error);
    if (fileData.empty())
        return false;

    CSX_Parser csxParser(fileData);
    if (!csxParser.preParse(error))
        return false;

    int frameHeight;
    bool havePartialFrame = false;
    if (type == IntParam::kHeight) {
        frameHeight = param;
        if (csxParser.metaInfo().height % param != 0) {
            if (!keepPartialFrame) {
                LogFmt("Warning in {}: (csxHeight % frameHeight != 0) [csxHeight: {}, framesCount: {}, frameHeight: {}]",
                       StringUtils::filename(fileName), csxParser.metaInfo().height, csxParser.metaInfo().height / param, frameHeight);
            }
            havePartialFrame = true;
        }
    } else if (type == IntParam::kCount) {
        frameHeight = csxParser.metaInfo().height / param;
        if (csxParser.metaInfo().height % param != 0) {
            if (!keepPartialFrame) {
                LogFmt("Warning in {}: (csxHeight % framesCount != 0) [csxHeight: {}, framesCount: {}, frameHeight: {}]",
                       StringUtils::filename(fileName), csxParser.metaInfo().height, param, frameHeight);
            }
            havePartialFrame = true;
        }
    }

    // Кадры одинаковой высоты
    int countTextures = csxParser.metaInfo().height / frameHeight;
    if (countTextures > 0) {
        std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surfacePtr{
            SDL_CreateSurface(csxParser.metaInfo().width, frameHeight, SDL_PIXELFORMAT_INDEX8),
            SDL_DestroySurface
        };

        if (!surfacePtr) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        for (int i = 0; i < countTextures; ++i) {
            Tracy_ZoneScopedN("Create texture");
            Tracy_ZoneTextF("%d", i);
            int lineIndexStart = i * frameHeight;
            csxParser.parseLinesToSurface(surfacePtr.get(), true, lineIndexStart, frameHeight, false, error);
            Texture texture = Texture::createFromSurface(renderer, surfacePtr.get(), error);
            if (!texture) {
                return false;
            }

            //SDL_SetTexturePalette(texture.get(), csxParser.metaInfo().pallete);
            setTextureModes(texture);
            outTextures.push_back(std::move(texture));
        }
    }

    // Если высота не делится нацело добавим ещё один кадр с остатком этой высоты
    if (keepPartialFrame && havePartialFrame) {
        int lineIndexStart = countTextures * frameHeight;
        int partialHeight = csxParser.metaInfo().height - lineIndexStart;

        std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> partSurfacePtr = {
            SDL_CreateSurface(csxParser.metaInfo().width, partialHeight, SDL_PIXELFORMAT_INDEX8),
            SDL_DestroySurface
        };

        if (!partSurfacePtr) {
            if (error)
                *error = SDL_GetError();
            return false;
        }

        csxParser.parseLinesToSurface(partSurfacePtr.get(), true, lineIndexStart, partialHeight, false, error);
        Texture texture = Texture::createFromSurface(renderer, partSurfacePtr.get(), error);
        if (!texture) {
            return false;
        }

        //SDL_SetTexturePalette(texture.get(), csxParser.metaInfo().pallete);
        setTextureModes(texture);
        outTextures.push_back(std::move(texture));
    }
    return true;
}

void TextureLoader::setTextureModes(Texture& texture)
{
    SDL_SetTextureBlendMode(texture.get(), SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(texture.get(), SDL_SCALEMODE_NEAREST); // Важно для встройки Intel. Без этого флага даёт артефакты при выводе INDEX8 текстур.
}
