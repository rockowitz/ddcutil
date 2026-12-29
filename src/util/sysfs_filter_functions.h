/** \file sysfs_filter_functions.h
  */

//// Copyright (C) 2021-2025 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef SYSFS_FILTER_FUNCTIONS_H_
#define SYSFS_FILTER_FUNCTIONS_H_

#include <stdbool.h>

#include "data_structures.h"

// DRM connector exclusion

typedef bool (*Card_Connector_Exclusion_Func)(const char * connector_name);
void set_card_connector_exclusion_func(Card_Connector_Exclusion_Func func);
bool is_excluded_card_connector(const char * connector_name);

// Filename_Filter_Func

bool predicate_cardN(          const char * value);
bool predicate_cardN_connector(const char * value);
bool predicate_cardN_connector_unfiltered(const char * value);
bool predicate_i2c_N(          const char * value);
bool predicate_any_D_00hh(     const char * value);

// Filename_Filter_Func_With_Arg

bool fn_equal(              const char * filename, const char * val);
bool fn_starts_with(        const char * filename, const char * val);
bool predicate_exact_D_00hh(const char * value,    const char * sbusno);

// Dir_Filter_Func

bool is_drm_connector(     const char * dirname, const char * simple_fn);
bool is_i2cN_dir(          const char * dirname, const char * fn_ignored); // for e.g. dirname i2c-3
bool is_drm_dp_aux_subdir( const char * dirname, const char * val);
bool is_card_connector_dir(const char * dirname, const char * simple_fn); // for e.g. card0-DP-1
bool is_cardN_dir(         const char * dirname, const char * simple_fn); // for e.g. card0
bool has_class_display_or_docking_station(const char * dirname, const char * simple_fn);
bool has_class_display(                   const char * dirname, const char * simple_fn);

#endif /* SYSFS_FILTER_FUNCTIONS_H_ */
