/** @file ddc_vcp_version.h
 *
 * Functions to read the VCP (MCCS) version from a display.
 * These functions are in a separate source file to simplify
 * the acyclic graph of #includes within the ddc source directory.
 *
 * The functions that return the version, get_vcp_version_by_dh() etc.,
 * are in base/vcp_version_base.c.
 */

// Copyright (C) 2014-2025 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef DDC_VCP_VERSION_H_
#define DDC_VCP_VERSION_H_

#include "base/displays.h"
#include "base/vcp_version.h"
#include "base/vcp_version_base.h"

DDCA_MCCS_Version_Spec set_vcp_version_xdf_by_dh(Display_Handle * dh);

void init_ddc_vcp_version();

#endif /* DDC_VCP_VERSION_H_ */
