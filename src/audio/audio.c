/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"

const char *inq_audio_name(void)
{
    return "audio";
}

unsigned int inq_audio_api_version(void)
{
    return 1u;
}
