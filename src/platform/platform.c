/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform.h"

const char *inq_platform_name(void)
{
    return "platform";
}

unsigned int inq_platform_api_version(void)
{
    return 1u;
}
