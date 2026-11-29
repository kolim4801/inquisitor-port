/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdio.h>
#include <string.h>

#include "core/core.h"
#include "platform/platform.h"
#include "input/input.h"
#include "vfs/vfs.h"
#include "fmt/fmt.h"
#include "text/text.h"
#include "sim/sim.h"
#include "ai/ai.h"
#include "render/render.h"
#include "ui/ui.h"
#include "audio/audio.h"
#include "video/video.h"
#include "endgame/endgame.h"

#define CHECK(cond)                                     \
    do {                                                \
        if (!(cond)) {                                  \
            fprintf(stderr, "%s:%d: check failed: %s\n", \
                    __FILE__, __LINE__, #cond);          \
            return 1;                                   \
        }                                               \
    } while (0)

#define CHECK_COMPONENT_VER(component, ver)                             \
    do {                                                                \
        const char *name = inq_##component##_name();                     \
        CHECK(name != NULL && strcmp(name, #component) == 0);           \
        CHECK(inq_##component##_api_version() == (ver));                 \
    } while (0)

#define CHECK_COMPONENT(component) CHECK_COMPONENT_VER(component, 1u)

int main(void)
{
    CHECK_COMPONENT(core);
    CHECK_COMPONENT(platform);
    CHECK_COMPONENT_VER(input, 2u);
    CHECK_COMPONENT(vfs);
    CHECK_COMPONENT(fmt);
    CHECK_COMPONENT(text);
    CHECK_COMPONENT_VER(sim, 2u);
    CHECK_COMPONENT(ai);
    CHECK_COMPONENT(render);
    CHECK_COMPONENT(ui);
    CHECK_COMPONENT(audio);
    CHECK_COMPONENT(video);
    CHECK_COMPONENT(endgame);
    return 0;
}
