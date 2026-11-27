/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "sim.h"

const char *inq_sim_name(void)
{
    return "sim";
}

unsigned int inq_sim_api_version(void)
{
    return 1u;
}
