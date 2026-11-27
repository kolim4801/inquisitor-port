/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "video.h"

const char *inq_video_name(void)
{
    return "video";
}

unsigned int inq_video_api_version(void)
{
    return 1u;
}
