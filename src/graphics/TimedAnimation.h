#pragma once
#include <cassert>
#include <span>

#include "Texture.h"
#include "parsers/MDF_Parser.h"

struct TimedAnimation {

    int width() const { return this->textures.front()->w; }
    int height() const { return this->textures.front()->h; }

    void setTextures(std::span<const Texture> textures) {
        this->textures = textures;
        assert(!this->textures.empty());
    }

    void setTimes(uint64_t startTimeMs, uint64_t endTimeMs, uint64_t totalDurationMs, bool isReverse, const std::vector<MDF_Params>& params) {
        this->startTimeMs = startTimeMs;
        this->endTimeMs = endTimeMs;
        this->totalDurationMs = totalDurationMs;
        this->isReverse = isReverse;
        this->params = params;
    }

    void update(uint64_t currentTimeMs) {
        assert(totalDurationMs > 0);
        assert(this->params.size() >= 2);

        currentParam = &params.front();
        for (int i = 0; (i + 1) < params.size(); ++i) {
            const MDF_Params& paramL = params[i];
            const MDF_Params& paramR = params[i + 1];

            if (currentTimeMs >= paramL.animationTimeMs && currentTimeMs < paramR.animationTimeMs) {
                currentParam = &params[i];
                break;
            }
        }

        this->currentTimeMs = currentTimeMs;
        active = (currentTimeMs >= startTimeMs && currentTimeMs < endTimeMs);
    }

    const Texture& currentTexture() const {
        assert(currentTimeMs >= 0 && currentTimeMs < totalDurationMs);
        int correctedTime = currentTimeMs - currentParam->animationTimeMs;
        int currentFrame = currentParam->nFrame + (correctedTime / currentParam->delayMs);

        if (currentFrame >= textures.size()) {
            currentFrame = textures.size() - 1;
        }

        // dark_boiling_blood
        // dark_sendlife
        // elem_oledinenie
        if (isReverse) {
            currentFrame = textures.size() - 1 - currentFrame;

            if (currentFrame < 0) {
                currentFrame = 0;
            }
        }

        return textures[currentFrame];
    }

    float currentAlpha() const {
        return currentParam->alpha;
    }

    bool isActive() const { return active; }

    uint64_t getTotalDurationMs() const {
        return totalDurationMs;
    }

private:
    std::span<const Texture> textures;
    uint64_t startTimeMs = 0;
    uint64_t endTimeMs = 0;
    uint64_t totalDurationMs = 0;
    bool isReverse = false;
    std::vector<MDF_Params> params;

    uint64_t currentTimeMs = 0;
    const MDF_Params* currentParam = nullptr;
    bool active = false;
};

