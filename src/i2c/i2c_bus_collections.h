/** @file i2c_bus_collections.h
 *  Operations on multiple /dev/i2c devices
 */

// Copyright (C) 2018-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef I2C_BUS_COLLECTIONS_H_
#define I2C_BUS_COLLECTIONS_H_

/** \cond */
#include <glib-2.0/glib.h>
#include <stdbool.h>
/** \endcond */

#include "util/data_structures.h"
#include "util/error_info.h"
#include "util/string_util.h"

#include "base/i2c_bus_base.h"

extern int  i2c_businfo_async_threshold;
extern bool force_failure_i2c_all_relevant_i2c_buses_rw;
extern bool force_failure_i2c_all_edids_readable_using_i2c;

// Bus inventory - detect and probe buses
Byte_Value_Array i2c_get_device_numbers_by_existence_test(bool include_ignorable_devices);
Byte_Value_Array i2c_get_device_numbers_using_readdir(bool include_ignorable_devices);
#ifdef ENABLE_UDEV
Byte_Value_Array i2c_get_device_numbers_using_udev(bool include_ignorable_devices);
#endif
Byte_Value_Array i2c_detect_attached_buses();
Bit_Set_256      i2c_buses_bitset_from_businfo_array(GPtrArray * buses, bool only_connected);   // buses: array of I2C_Bus_Info
GPtrArray *      i2c_detect_buses0();
#ifdef MAINTAINED_CONNECTOR_ARRAY
void        extended_bus_detection();
#endif
#ifdef MAINTAINED_CONNECTOR_ARRAY
bool        update_sys_drm_connector_by_edid(I2C_Bus_Info * businfo);
#endif
int              i2c_detect_buses();            // creates internal array of Bus_Info for I2C buses
I2C_Bus_Info *   i2c_detect_single_bus(int busno);

void             i2c_exclude_drivers(Null_Terminated_String_Array drivers);
void             i2c_exclude_sysfs_drm_for_drivers(Null_Terminated_String_Array drivers);
bool             i2c_bus_driver_is_excluded(int busno);

Bit_Set_256      i2c_detect_attached_buses_as_bitset();
Bit_Set_256      i2c_filter_buses_w_edid_as_bitset(Bit_Set_256 bs_all_buses, bool * eacces_loc);
Bit_Set_256      i2c_buses_w_edid_as_bitset();

Error_Info *     i2c_all_relevant_i2c_buses_rw();
#ifdef UNUSED
Error_Info *     i2c_all_edids_readable_using_i2c();
#endif
bool             i2c_all_relevant_buses_group_i2c_rw();
bool             i2c_all_relevant_buses_rw_by_inode();

void init_i2c_bus_collections();

#endif /* I2C_BUS_COLLECTIONS_H_ */
