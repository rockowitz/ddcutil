/** @file vcp_version_base.h
 *
 * Functions to obtain the VCP (MCCS) version for a display.
 */

// Copyright (C) 2014-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef VCP_VERSION_BASE_H_
#define VCP_VERSION_BASE_H_

#include "base/displays.h"
#include "base/vcp_version.h"

/** Reads the VCP version from the display and saves it in dh->dref->vcp_version_xdf */
typedef DDCA_MCCS_Version_Spec (*Vcp_Version_Xdf_By_Dh_Func)(Display_Handle * dh);
/** Opens the display, reads and saves the VCP version as for #Vcp_Version_Xdf_By_Dh_Func, closes it */
typedef DDCA_MCCS_Version_Spec (*Vcp_Version_Xdf_By_Dref_Func)(Display_Ref * dref);

void set_vcp_version_xdf_funcs(
      Vcp_Version_Xdf_By_Dh_Func    by_dh_func,
      Vcp_Version_Xdf_By_Dref_Func  by_dref_func);

DDCA_MCCS_Version_Spec get_overriding_vcp_version(Display_Ref * dref);
DDCA_MCCS_Version_Spec get_saved_vcp_version(Display_Ref * dref);
DDCA_MCCS_Version_Spec get_vcp_version_by_dh(    Display_Handle * dh);
DDCA_MCCS_Version_Spec get_vcp_version_by_dref(  Display_Ref *    dref);

void init_vcp_version_base();

#endif /* VCP_VERSION_BASE_H_ */
