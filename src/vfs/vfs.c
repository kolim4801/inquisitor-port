/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "vfs.h"

const char *inq_vfs_name(void)
{
    return "vfs";
}

unsigned int inq_vfs_api_version(void)
{
    return 1u;
}
