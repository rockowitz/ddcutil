/** @file sysfs_base.c */

 // Copyright (C) 2020-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later


#include "config.h"
#include "base/parms.h"

/** \cond */
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glib-2.0/glib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
/** \endcond */

#include "util/coredefs.h"
#include "util/data_structures.h"
#include "util/debug_util.h"
#include "util/drm_card_connector_util.h"
#include "util/edid.h"
#include "util/file_util.h"
#include "util/glib_string_util.h"
#include "util/i2c_util.h"
#include "util/report_util.h"
#include "util/string_util.h"
#include "util/subprocess_util.h"
#include "util/sysfs_filter_functions.h"
#include "util/sysfs_i2c_util.h"
#include "util/sysfs_util.h"
#include "util/utilrpt.h"

#include "public/ddcutil_types.h"

#include "base/core.h"
#include "base/i2c_bus_base.h"
#include "base/rtti.h"

#include "sysfs_simple.h"

#include "sysfs_base.h"


static const DDCA_Trace_Group  TRACE_GROUP = DDCA_TRC_SYSFS;

//
// Globals
//

bool force_sysfs_unreliable = false;
bool force_sysfs_reliable = false;

// If true, sysfs_connector_directories_exist() returns false, as though the
// video driver exposed no connectors in sysfs.
bool force_no_sysfs_connector_directories = false;

// Drivers whose DRM connector attributes are not to be read (option
// --ignore-sysfs-drm-for-driver).  is_sysfs_reliable_for_driver() reports
// them unreliable, and i2c_bus_collections.c excludes their connectors from
// enumeration.  Their /dev/i2c-N devices are still used.
static Null_Terminated_String_Array sysfs_drm_ignored_drivers = NULL;

//
// Predicate Functions
//

/** Tests if a filename has the form of an I2C slave device directory,
 *  i.e. D-00hh -- a bus number, a hyphen, and a 4 digit hex address,
 *  e.g. 4-0037, 4-0050.
 *
 *  Signature is that of a #Dir_Filter_Func, so **dirname** is accepted and
 *  ignored; only **simple_fn** is examined.
 *
 *  @param  dirname    directory containing the file, not used
 *  @param  simple_fn  filename to test
 *  @return true if the name matches, false if not
 */
bool is_n_nnnn(const char * dirname, const char * simple_fn) {
   bool result = predicate_any_D_00hh(simple_fn);
   DBGMSF(false,"dirname=%s. simple_fn=%s, returning %s", dirname, simple_fn, SBOOL(result));
   return result;
}


#ifdef NOT_NEEDED   // just set func arg to NULL
bool fn_any(const char * filename, const char * ignore) {
   DBGMSF(true, "filename=%s, ignore=%s: Returning true", filename, ignore);
   return true;
}
#endif


//
// *** Common Functions
//

#ifdef UNUSED
static
void add_video_device_to_array(
      const char * dirname,     //
      const char * fn,
      void *       data,
      int          depth)
{
   bool debug = false;
   DBGMSF(debug, "dirname=%s, fn=%s", dirname, fn);
   GPtrArray* accumulator = (GPtrArray*) data;
   char * s = g_strdup_printf("%s/%s", dirname, fn);
   g_ptr_array_add(accumulator, s);
   // RPT_ATTR_TEXT(    1, NULL, dirname, fn, "class");
   // RPT_ATTR_REALPATH(1, NULL, dirname, fn, "driver");
}


/** Gets all sysfs devices with class video device, i.e. x03
 *
 *  @return array of fully qualified device paths
 */
GPtrArray * get_sys_video_devices() {
   bool debug = false;
   GPtrArray * video_devices = g_ptr_array_new_with_free_func(g_free);
   DBGTRC_STARTING(debug, TRACE_GROUP, "video_devices=%p", video_devices);

   dir_filtered_ordered_foreach("/sys/bus/pci/devices",
                       has_class_display,      // filter function
                       NULL,                    // ordering function
                       add_video_device_to_array,
                       video_devices,                    // accumulator
                       -1);
   DBGTRC_DONE(debug, TRACE_GROUP,"Returning array with %d video devices", video_devices->len);
   return video_devices;
}
#endif



//
// Driver inquiry functions
//


//
// Sysfs_Connector_Names functions
//

 /** Adds a single connector name, e.g. card0-HDMI-1, to the accumulated
  *  list of all connections, and if the connector has a valid EDID, to
  *  the accumulated list of connectors having a valid EDID.
  *
  *  @param  dirname    directory to examine, <device>/drm/cardN
  *  @param  simple_fn  filename to examine
  *  @param  data       pointer to Sysfs_Connector_Names instance
  *  @param  depth      if >= 0, emits a report with this logical indentation depth
  */
STATIC
void get_sysfs_drm_add_one_connector_name(
      const char * dirname,     // <device>/drm/cardN
      const char * simple_fn,   // card0-HDMI-1 etc
      void *       data,        // pointer to Sysfs_Connector_Names collecting connector names
      int          depth)
{
   bool debug = false;
   Sysfs_Connector_Names * accum = (Sysfs_Connector_Names*) data;
   DBGMSF(debug, "Starting. dirname=%s, simple_fn=%s", dirname, simple_fn);

   g_ptr_array_add(accum->all_connectors, strdup(simple_fn));
   POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_NAME(simple_fn);
   bool collect = GET_ATTR_EDID(NULL, dirname, simple_fn, "edid");
   if (collect) {
      g_ptr_array_add(accum->connectors_having_edid, g_strdup(simple_fn));
      DBGMSF(debug, "Added connector %s", simple_fn);
   }
   DBGMSF(debug, "Connector %s has edid = %s", simple_fn, SBOOL(collect));
}


typedef struct {
   bool found;
} Found_Accumulator;

/** Reports whether one directory entry is a DRM connector directory,
 *  recording the fact in the accumulator.
 *
 *  Signature is that of a #Dir_Foreach_Terminatable_Func: returning true stops
 *  the traversal, so the first connector found ends the search.
 *
 *  @param  dirname      directory being scanned, e.g. /sys/class/drm
 *  @param  fn           entry to examine
 *  @param  accumulator  pointer to a Found_Accumulator, its **found** field set
 *                       to true if this entry is a connector directory
 *  @param  depth        logical indentation depth, unused
 *  @return true if this entry is a connector directory, i.e. stop scanning
 */
bool is_card_connector_dir1(
   const char *  dirname,
   const char *  fn,
   void *        accumulator,
   int           depth)
{
   bool debug = false;
   DBGF(debug, "dirname=%s, fn=%s, accumulator=%p", dirname, fn, accumulator);

   Found_Accumulator * accum = accumulator;
   bool found = is_drm_connector(dirname, fn);
   if (found)
      accum->found = true;

   DBGF(debug, "Returning %s", sbool(found));
   return found;
}


/** Checks whether /sys/class/drm contains any card connector directories.
 *
 *  A false result means the video driver does not expose connectors through
 *  sysfs at all, so nothing that reads connector attributes can work.
 *
 *  @return true if at least one connector directory exists, false if not
 *
 *  @remark
 *  The answer is determined once and cached in file static variables.  The set
 *  of connector directories does not change over the life of the process --
 *  individual connectors come and go, but not the driver's use of sysfs.
 *
 *  @remark
 *  Always false when force_no_sysfs_connector_directories is set.
 */
bool sysfs_connector_directories_exist() {
   bool debug = false;
   static bool executed = false;
   static bool found = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "executed = %s, force_no_sysfs_connector_directories = %s",
         sbool(executed), sbool(force_no_sysfs_connector_directories));

   if (force_no_sysfs_connector_directories) {
      found = false;
      executed = true;
   }
   else if (!executed) {
      char * dirname = SYS"/class/drm";
      Found_Accumulator accumulator;
      accumulator.found = false;
      dir_foreach_terminatable(
            dirname,
            NULL,
            is_card_connector_dir1,
            &accumulator,
            (debug) ? 1 : -1);
      found = accumulator.found;
      executed = true;
   }

   DBGTRC_RET_BOOL(debug, TRACE_GROUP, found, "");
   return found;
}


/** Checks /sys/class/drm for connectors for the names of all
 *  DRM connectors, and and the names for those having an EDID.
 *
 *  @return struct Sysfs_Connector_Names
 *
 *  @remark
 *  Note the result is returned on the stack, not the heap
 */
Sysfs_Connector_Names get_sysfs_drm_connector_names() {
   bool debug = false;
   const char * dname = SYS"/class/drm";
   DBGTRC_STARTING(debug, TRACE_GROUP, "Examining %s", dname);

   Sysfs_Connector_Names connector_names = {NULL, NULL};
   connector_names.all_connectors = g_ptr_array_new_with_free_func(g_free);
   connector_names.connectors_having_edid = g_ptr_array_new_with_free_func(g_free);

   dir_filtered_ordered_foreach(
                 dname,
                 is_card_connector_dir,   // filter function
                 NULL,                    // ordering function, defaults to indirect_strcmp()
                 get_sysfs_drm_add_one_connector_name,
                 &connector_names,      // accumulator
                 0);
   // g_ptr_array_sort(connector_names.all_connectors, gaux_ptr_strcasecmp);
   // g_ptr_array_sort(connector_names.connectors_having_edid, gaux_ptr_strcasecmp);

   DBGTRC_RET_STRUCT_VALUE(debug, DDCA_TRC_NONE, Sysfs_Connector_Names,
                                  dbgrpt_sysfs_connector_names, connector_names);
   return connector_names;
 }


/** Adds the current connector name, e.g. card0-HDMI-1, to an array of names.
 *
 *  @param  dirname    directory being scanned, ignored
 *  @param  simple_fn  connector name to be added
 *  @param  data       pointer to the GPtrArray collecting the names
 *  @param  depth      ignored
 */
STATIC
void get_sysfs_drm_add_one_connector_name_only(
      const char * dirname,
      const char * simple_fn,
      void *       data,
      int          depth)
{
   g_ptr_array_add((GPtrArray*) data, g_strdup(simple_fn));
}


/** Returns the names of all DRM connectors in /sys/class/drm, sorted.
 *
 *  Same list as the all_connectors array of get_sysfs_drm_connector_names(),
 *  but reads no connector attributes.  That function also reads every
 *  connector's edid attribute to fill connectors_having_edid, which a caller
 *  needing only the names would pay for on every call.  A lookup by bus
 *  number is made for each I2C bus on every display watch scan, so the cost
 *  multiplies; and reading an edid attribute takes a DRM mutex, which a
 *  suspending driver may hold (issue #659).
 *
 *  @return array of connector names, caller must free
 */
GPtrArray * get_sysfs_drm_connector_names_only() {
   bool debug = false;
   const char * dname = SYS"/class/drm";
   DBGTRC_STARTING(debug, TRACE_GROUP, "Examining %s", dname);

   GPtrArray * names = g_ptr_array_new_with_free_func(g_free);
   dir_filtered_ordered_foreach(
                 dname,
                 is_card_connector_dir,   // filter function
                 NULL,                    // ordering function, defaults to indirect_strcmp()
                 get_sysfs_drm_add_one_connector_name_only,
                 names,                   // accumulator
                 0);
   // g_ptr_array_sort(names, gaux_ptr_strcasecmp);

   DBGTRC_DONE(debug, TRACE_GROUP, "Returning %d connector names", names->len);
   return names;
}


/** Tests if two Sysfs_Connector_Names instances have the same lists
 *  for all connectors and for connectors having a valid EDID
 *
 *  @param cn1  first  instance
 *  @param cn2  second instance
 *  @return     true if the arrays in each instance contain the same connector names
 */
bool sysfs_connector_names_equal(Sysfs_Connector_Names cn1, Sysfs_Connector_Names cn2) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "");
   if (IS_DBGTRC(debug, DDCA_TRC_NONE)) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "cn1 = %p:", cn1);
      dbgrpt_sysfs_connector_names(cn1, 1);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "cn2 = %p:", cn2);
      dbgrpt_sysfs_connector_names(cn2, 1);
   }

   bool result = gaux_unique_string_ptr_arrays_equal(cn1.all_connectors,
                                                     cn2.all_connectors);
   result &= gaux_unique_string_ptr_arrays_equal(cn1.connectors_having_edid,
                                                 cn2.connectors_having_edid);

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, result, "");
   return result;
}


/** Emit a debugging report of a #Sysfs_Connector_Names instance.
 *
 *  @param connector_names   Sysfs_Connector_Names instance, not a pointer
 *  @param depth             logical indentation depth
 */
void dbgrpt_sysfs_connector_names(Sysfs_Connector_Names connector_names, int depth) {
   rpt_vstring(depth, "all_connectors         @%p: %s", connector_names.all_connectors,
                      join_string_g_ptr_array_t(connector_names.all_connectors,         ", ") );
   rpt_vstring(depth, "connectors_having_edid @%p: %s", connector_names.connectors_having_edid,
                      join_string_g_ptr_array_t(connector_names.connectors_having_edid, ", ") );

   #ifdef FOR_DEBUGGING
   rpt_vstring(depth, "all_connectors         @%p:", connector_names.all_connectors);
   rpt_vstring(depth+3, "%s", join_string_g_ptr_array_t(connector_names.all_connectors,         ", ") );
   rpt_vstring(depth, "connectors_having_edid         @%p:", connector_names.connectors_having_edid);
   rpt_vstring(depth+3, "%s", join_string_g_ptr_array_t(connector_names.connectors_having_edid,         ", ") );
#endif
}


/** Frees the two string arrays a #Sysfs_Connector_Names holds.
 *
 *  @param  names_struct  struct whose contents are to be freed
 *
 *  @remark
 *  Frees the contents, not the struct, which is passed and returned by value
 *  rather than allocated.  The caller's copy still holds the freed pointers
 *  afterward, so it must not be used again.
 */
void free_sysfs_connector_names_contents(Sysfs_Connector_Names names_struct) {
   if (names_struct.all_connectors) {
      g_ptr_array_free(names_struct.all_connectors, true);
      names_struct.all_connectors = NULL;
   }
   if (names_struct.connectors_having_edid) {
      g_ptr_array_free(names_struct.connectors_having_edid, true);
      names_struct.connectors_having_edid = NULL;
   }
}


/** Deep copies a #Sysfs_Connector_Names, duplicating both string arrays and
 *  every string in them.
 *
 *  @param  original  struct to copy
 *  @return copy, whose contents the caller frees using
 *          #free_sysfs_connector_names_contents()
 */
Sysfs_Connector_Names copy_sysfs_connector_names_struct(Sysfs_Connector_Names original) {
   Sysfs_Connector_Names result = {NULL, NULL};
   result.all_connectors = gaux_deep_copy_string_array(original.all_connectors);
   result.connectors_having_edid = gaux_deep_copy_string_array(original.connectors_having_edid);
   return result;
}

// End of Sysf_Connector_Names functions


// Note: On amdgpu, for DP device realpath is connector with EDID, for HDMI and DVI device is adapter


/** Searches connectors for one with matching EDID
 *
 *  @param  connector_names  array of connector names
 *  @param  edid             pointer to 128 byte EDID
 *  @return name of connector with matching EDID (caller must free)
 */
char * find_sysfs_drm_connector_name_by_edid(
            GPTRARRAY(char*) * connector_names,
            Byte * edid) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "edid=%p", edid);

   char * result = NULL;
   for (int ndx = 0; ndx < connector_names->len; ndx++) {
      char * connector_name = g_ptr_array_index(connector_names, ndx);
      GByteArray * sysfs_edid;
      int depth = (debug) ? 1 : -1;
      POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_NAME(connector_name);
      RPT_ATTR_EDID(depth, &sysfs_edid, "/sys/class/drm", connector_name, "edid");
      if (sysfs_edid) {
         if (sysfs_edid->len >= 128 && memcmp(sysfs_edid->data, edid, 128) == 0)
            result = g_strdup(connector_name);
         g_byte_array_free(sysfs_edid, true);
         if (result)
            break;
      }
   }

   DBGTRC_RET_STRING(debug, DDCA_TRC_I2C, result, "");
   return result;
}


/** Given a DRM connector name, returns the I2C bus number
 *
 *  First tries to get the bus number from /sys. If unsuccessful,
 *  scans all I2C_Bus_Info records.
 *
 *  @param  connector_name   DRM connector name
 *  @return I2C bus number, -1 if not found
 *
 *  @remark
 *  Does checking connector bus numbers first really gain anything?
 */

int search_all_businfo_records_by_connector_name(char *connector_name) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "connector_name = |%s|", connector_name);

   // reads connector dir directly, i.e. does not retrieve persistent data structure
   //  Sys_Drm_Connector * conn = get_drm_connector(connector_name, debug_depth);
   // int busno = conn->i2c_busno;
   // free(conn);
   Connector_Bus_Numbers *cbn = calloc(1, sizeof(Connector_Bus_Numbers));
   get_connector_bus_numbers("/sys/class/drm", connector_name, cbn);
   int busno = cbn->i2c_busno;
   free_connector_bus_numbers(cbn);
   if (busno < 0) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Examining businfo records...");
      // look through all businfo records for one with the connector name
      // Hold all_i2c_buses_mutex: the display watch thread may be adding
      // or removing entries concurrently.
      g_mutex_lock(&all_i2c_buses_mutex);
      for (int ndx = 0; ndx < all_i2c_buses->len; ndx++) {
         I2C_Bus_Info *businfo = g_ptr_array_index(all_i2c_buses, ndx);
         DBGMSG("Examining businfo record for bus %d, I2C_BUS_PROBED=%s, connector_found_by=%s",
               businfo->busno, sbool(businfo->flags & I2C_BUS_PROBED),
               drm_connector_found_by_name(businfo->drm_connector_found_by));
         // need to check if businfo record is valid?
         if (streq(businfo->drm_connector_name, connector_name)) {
            busno = businfo->busno;
            break;
         }
      }
      g_mutex_unlock(&all_i2c_buses_mutex);
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "returning busno %d", busno);
   return busno;
}


//
// sysfs reliability
//

/** List of video drivers known to reliably report sysfs attributes
 *  edid, status, and enabled, as monitors are disconnected and connected.
 *
 *  Why the nvidia driver (proprietary and open) is not in this list:
 *  Its connector attributes are not automatically updated.  Reading an
 *  attribute returns a cached value; nothing is probed.
 *  - status and edid change only when something probes the connector, i.e.
 *    calls its fill_modes() function: on a hotplug, nvidia-drm 550 did so
 *    from output_poll_changed(), which kernel 7.0 no longer has.  Otherwise
 *    the refresh comes from userspace (DRM_IOCTL_MODE_GETCONNECTOR, normally
 *    from the compositor) or an in-kernel client such as fbdev emulation.
 *    Under a compositor that probes on every hotplug they have been observed
 *    correct (580.178.04).  Without one they can be stale: status still
 *    "disconnected" with a monitor attached, or edid that of a monitor since
 *    removed.
 *  - dpms and enabled are set only on a modeset commit, and reflect whether
 *    the compositor last turned the output on or off, not the monitor's
 *    state.  nvidia-drm 550 never sets them: enabled is always "disabled" and
 *    dpms always "On".  580 sets them on connected connectors; a disconnected
 *    connector keeps a leftover value.
 *  - There is no ddc link, i2c-N subdirectory, or drm_dp_aux device, so
 *    a bus can be joined to its connector only by EDID comparison.
 */
static const char* known_reliable_drivers[] = {
      "i915",
       "xe",
       "amdgpu",
       "radeon",
       "nouveau",
       NULL};


/** Specify drivers whose DRM connector attributes are not to be read
 *  (option --ignore-sysfs-drm-for-driver).
 *
 *  @param drivers  null terminated array of driver names, may be NULL
 *
 *  The array is copied.
 */
void set_sysfs_drm_ignored_drivers(Null_Terminated_String_Array drivers) {
   bool debug = false;
   ntsa_free(sysfs_drm_ignored_drivers, true);   // safe if NULL
   sysfs_drm_ignored_drivers =
         (drivers && ntsa_length(drivers) > 0) ? ntsa_copy(drivers, true) : NULL;

   char * s = (sysfs_drm_ignored_drivers) ? g_strjoinv(", ", sysfs_drm_ignored_drivers) : NULL;
   DBGTRC_EXECUTED(debug, TRACE_GROUP, "sysfs_drm_ignored_drivers: %s", s);
   g_free(s);
}


/** Reports whether any drivers were named by --ignore-sysfs-drm-for-driver.
 *
 *  @return true if at least one driver was named
 */
bool sysfs_drm_ignored_drivers_exist() {
   return sysfs_drm_ignored_drivers != NULL;
}


/** Reports whether the DRM connector attributes of a driver are not to be
 *  read (option --ignore-sysfs-drm-for-driver).
 *
 *  @param  driver_name  driver name, e.g. nvidia, may be NULL
 *  @return true if the driver was named, false if not or driver_name is NULL
 */
bool is_sysfs_drm_ignored_for_driver(const char * driver_name) {
   bool result = driver_name && sysfs_drm_ignored_drivers &&
                 ntsa_find(sysfs_drm_ignored_drivers, driver_name) >= 0;
   return result;
}


/** Reports whether a video driver can be relied on to keep the DRM connector
 *  attributes edid, status, and enabled current as displays are connected and
 *  disconnected.
 *
 *  @param  driver_name  driver name, e.g. i915
 *  @retval true  the driver is reliable
 *  @retval false the driver is unreliable, or driver_name is null
 *
 *  @remark
 *  True for the drivers sharing the kernel's DRM implementation, and for any
 *  driver when the user has asserted --force-sysfs-reliable.  Notably false
 *  for nvidia.  See the comment block above #known_reliable_drivers[].
 *  Always false for a driver named by --ignore-sysfs-drm-for-driver.
 *
 *  @remark
 *  This is the base function on which all reliability related functions
 *  ultimately depend.
 *
 */
bool is_sysfs_reliable_for_driver(const char * driver_name) {
   bool debug = false;

   bool result = false;
   // A driver named by --ignore-sysfs-drm-for-driver is never reliable, not
   // even under force_sysfs_reliable: reliable would send callers to read
   // the connector attributes the user asked not to be read.
   // force_sysfs_unreliable is tested before force_sysfs_reliable, so it wins
   // when both flags are set.  is_sysfs_reliable() orders them the same way.
   if (is_sysfs_drm_ignored_for_driver(driver_name))
      result = false;
   else if (force_sysfs_unreliable)
      result = false;
   else if (force_sysfs_reliable)
      result = true;
   else if (driver_name)
      result = (exactly_matches_any(driver_name, known_reliable_drivers) >= 0);

   DBGTRC_EXECUTED(debug, DDCA_TRC_NONE, "driver_name=%s, returning %s",
                                         driver_name, sbool(result));
   return result;
}


/** Reports whether the DRM attributes of one connector can be relied on,
 *  by finding the driver of the adapter behind it and testing that.
 *
 *  @param  connector_name  DRM connector name, e.g. card1-DP-1
 *  @return true if the connector's driver is reliable, false if not
 */
bool is_sysfs_reliable_for_connector(const char * connector_name) {
   bool debug = false;
   bool result = false;

   char buf[PATH_MAX];
   g_snprintf(buf, PATH_MAX, "/sys/class/drm/%s", connector_name);
   char * driver = find_bound_driver(buf, -1);
   result = is_sysfs_reliable_for_driver(driver);
   free(driver);   // safe if NULL

   DBGTRC_EXECUTED(debug, DDCA_TRC_NONE, "connector_name=%s, returning %s",
                                         connector_name, sbool(result));
   return result;
}


/** Reports whether a DRM connector's status attribute says that no display
 *  is attached, for a driver whose status can be trusted to be current
 *  whenever its edid attribute is read.
 *
 *  @param  connector_name  DRM connector name, e.g. card1-DP-1
 *  @return true if the driver is i915 or xe and status is "disconnected",
 *          false otherwise
 *
 *  @remark
 *  xe uses i915's display code.
 *  @remark
 *  On i915 the hotplug work sets status before the udev event is sent, in
 *  both directions, but on disconnect the edid attribute of a DisplayPort
 *  connector (and of an HDMI connector on display version 11 and later)
 *  keeps the departed monitor's EDID until the connector is next probed,
 *  normally by the compositor after it receives the event.  Checking
 *  status first keeps that stale EDID from being taken as a display.
 *  @remark
 *  Not done for other drivers.  amdgpu does not set status in its hotplug
 *  handling, so status lags as edid does; nouveau clears edid itself.
 */
bool sysfs_connector_reports_disconnected(const char * connector_name) {
   bool debug = false;
   bool result = false;

   char buf[PATH_MAX];
   g_snprintf(buf, PATH_MAX, "/sys/class/drm/%s", connector_name);
   char * driver = find_bound_driver(buf, -1);
   if ( (streq(driver, "i915") || streq(driver, "xe")) &&     // streq() handles NULL
        !is_sysfs_drm_ignored_for_driver(driver) )
   {
      char * status = NULL;
      GET_ATTR_TEXT(&status, "/sys/class/drm", connector_name, "status");
      result = streq(status, "disconnected");
      free(status);
   }
   free(driver);   // safe if NULL

   DBGTRC_EXECUTED(debug, DDCA_TRC_NONE, "connector_name=%s, returning %s",
                                         connector_name, sbool(result));
   return result;
}


/** Reports whether sysfs attributes for the DRM connector associated with an
 *  I2C bus number reliably reflect display connection and disconnection.
 *
 *  @param  busno  I2C bus number
 *  @return true if reliable, false if not
 */
bool is_sysfs_reliable_for_busno(int busno) {
   char * driver = get_driver_for_busno(busno);
   bool result = is_sysfs_reliable_for_driver(driver);
   free(driver);
   return result;
}


#ifdef UNUSED
typedef struct {
   bool     known_good_driver_seen;
   bool     nvidia_driver_seet;
   bool     other_driver_seen;
} Sysfs_Reliability_Accumulator;
#endif

static bool drm_reliability_checked = false;
static bool other_drivers_seen = false;
static bool nvidia_connectors_exist = false;
static bool known_good_drivers_seen = false;
static bool unresolvable_connector_name_seen = false;


void set_unresolvable_connector_name_encountered() {
   unresolvable_connector_name_seen = true;
}

void reset_drm_reliability_checks() {
   drm_reliability_checked = false;
   other_drivers_seen = false;
   nvidia_connectors_exist = false;
   known_good_drivers_seen = false;
   unresolvable_connector_name_seen = false;
}


/* ISSUE_641 - tolerating a /sys/class/drm entry that does not resolve
 *
 * Parked, not enabled.  The triggering configuration appears to be rare and the
 * current behavior, while imperfect, is safe.  What follows is the analysis, so
 * that enabling it later does not require redoing it.
 *
 * The state.  A GPU whose PCI device is blocked or unbound at runtime can leave
 * entries in /sys/class/drm that are listed but do not resolve: stat() and
 * readlink() return ENOENT, ls shows l??????????.  Reported in issue #641 for
 * cardwire, a hybrid graphics switcher, running in its Secure Boot fallback
 * mode, where the dGPU's PCI device is denied rather than cleanly removed.
 * supergfxctl and similar tools can produce the same state.
 *
 * What is not fixed is that the leaf functions of the /sys/class/drm walks still
 * take such an entry for a connector.  The filter functions those walks are
 * given - predicate_cardN_connector(), is_drm_connector() - test only that the
 * entry name has the syntax of a card-connector directory, which is their whole
 * job; whether the entry is usable belongs to the function that processes it.
 * So each leaf function would test that the entry resolves and contribute
 * nothing when it does not:
 *
 *   check_connector_reliability()       the one that matters.  The driver lookup
 *      for a dangling entry returns NULL, indistinguishable from an
 *      unrecognized driver, so other_drivers_seen is set and is_sysfs_reliable()
 *      reports false for the whole system - disabling the sysfs accelerations
 *      for the working card on account of one that is not in use.
 *   one_drm_connector0()               builds a Sys_Drm_Connector whose every
 *      attribute read failed, adding a record with connector_id -1 and no EDID,
 *      and emitting two "Unexpected error.  Unable to open sysfs directory"
 *      messages while doing so.
 *   check_connector_id_present()       takes the entry for a connector lacking
 *      connector_id, so it answers false for the system and terminates the walk,
 *      and the real connectors after it are never examined.
 *   check_connector_id(), check_busno() cannot be misled -
 *      get_connector_bus_numbers() opens with i2c_busno and connector_id at -1 -
 *      but are included for uniformity.
 *
 * Why this is not urgent.
 *
 * - is_sysfs_reliable() currently has no caller, so check_sysfs_reliability()
 *   and check_connector_reliability() are unreachable outside the unit tests.
 * - all_sys_drm_connectors_have_connector_id_direct() is called only from
 *   ddc_common_init.c, inside #ifdef NOT_HERE, and
 *   get_sys_drm_connector_name_by_connector_id() and
 *   get_sys_drm_connector_name_by_busno() have no callers at all.
 * - When a switcher unbinds the device properly the i2c adapters are destroyed,
 *   the /dev/i2c nodes disappear, and display watch already handles it as bus
 *   detach: the bus enters bs_attached_buses_removed, dw_common.c calls
 *   i2c_remove_businfo_by_busno(), and a DISPLAY_DISCONNECTED event is emitted.
 *   On switch back a fresh businfo is built and the connector rediscovered,
 *   which is required in any case because the i2c core recycles bus numbers and
 *   DRM reassigns connector ids.  Only the block-without-unbind case, where the
 *   node persists, is left, and there the buses are simply probed and found
 *   empty.
 *
 * What enabling this does not address.  is_sysfs_reliable() caches its answer -
 * drm_reliability_checked is set once and never reset, and _ddca_terminate is a
 * library destructor so a long lived client gets one scan per process.  With
 * these tests enabled, a scan taken while a dGPU is blocked sees only the
 * working driver and caches "reliable"; if the dGPU is later restored, the cache
 * is then wrong in the unsafe direction - ddcutil would trust sysfs edid, status
 * and enabled for connectors whose driver does not maintain them.  Without these
 * tests the dangling entries make the cached answer false, which is wrong but
 * conservative.  Enabling ISSUE_641 therefore requires either invalidating
 * drm_reliability_checked where the bus set is rebuilt, or removing the
 * system-wide roll-up in favor of the per-driver and per-busno functions, which
 * are computed fresh on every call and are what every live caller uses.
 */

static
void check_connector_reliability(
            const char *  dirname,
            const char *  fn,
            void *        accumulator, // ignored
            int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dirname=|%s|, fn=|%s|", dirname, fn);
   int debug_depth = (debug) ? 1 : -1;

   // Sysfs_Reliability_Accumulator * accum = accumulator;
   char buf[PATH_MAX];
   g_snprintf(buf, PATH_MAX, "%s/%s", dirname, fn);

   bool resolves = true;
#ifdef ISSUE_641
   // See the ISSUE_641 comment block above.  Nothing is known about an entry
   // that does not resolve, so contribute nothing.
   resolves = RPT_ATTR_NOTE_SUBDIR(debug_depth, NULL, buf);
#endif
   if (resolves) {
      char * driver = find_bound_driver(buf, debug_depth);

      if (streq(driver, "nvidia")) {
         // accum->nvidia_driver_seet = true;
          nvidia_connectors_exist = true;
      }
      else if (is_sysfs_reliable_for_driver(driver)) {
            // accum->known_good_driver_seen = true;
            known_good_drivers_seen = true;
      }
      else {
         // accum->other_driver_seen = true;
          other_drivers_seen = true;
      }

      free(driver);
   }

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "resolves=%s", sbool(resolves));
}


/** If drm reliability has not yet been checked, sets globals:
  *     #drm_reliability_checked
  *     #other_drivers_seen = false;
  *     #nvidia_connectors_exist
  *     #known_good_drivers_seen
  */
static
void check_sysfs_reliability() {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "");

   if (!drm_reliability_checked) {

      //    Sysfs_Reliability_Accumulator * accum = calloc(1, sizeof(Sysfs_Reliability_Accumulator));

      int depth=0;
      dir_foreach(
            "/sys/class/drm",
            predicate_cardN_connector,       // filter function
            check_connector_reliability,
            NULL,     // set globals instead of using accumulator
            depth);

      drm_reliability_checked = true;
   }

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "nvidia_connectors_exist=%s",
         sbool(nvidia_connectors_exist));
}


/** Reports whether sysfs attributes for all DRM connectors reliably reflect
 *  display connection and disconnection.
 *
 *  @return true if reliable, false if not
 */
bool is_sysfs_reliable() {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "force_sysfs_unreliable=%s, force_sysfs_reliable=%s",
         sbool(force_sysfs_unreliable), sbool(force_sysfs_reliable));

   bool result = true;
   // force_sysfs_unreliable, force_sysfs_reliable exist to facilitate testing
   if (force_sysfs_unreliable)
      result = false;
   else if (force_sysfs_reliable)
      result = true;

   else {
      if (!drm_reliability_checked)
         check_sysfs_reliability();
      if (other_drivers_seen)
         result = false;
      else if (nvidia_connectors_exist)
         result = false;
      else
         result = true;
   }

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, result,
                            "other_drivers_seen=%s, nvidia_connectors_exist=%s",
                            sbool(other_drivers_seen), sbool(nvidia_connectors_exist));
   return result;
}


/** Module initialization */


/** Frees the strings a #Sysfs_Basic_I2C_Info holds.
 *
 *  @param  info  struct whose contents are to be freed
 *
 *  @remark
 *  Frees the contents, not the struct, which is returned by value rather than
 *  allocated.  The caller's copy holds the freed pointers afterward.
 */
void free_sysfs_basic_i2c_info_contents(Sysfs_Basic_I2C_Info info) {
   free(info.driver);
   free(info.adapter_class);
}


/** Returns just the driver and adapter class for an I2C bus.
 *
 *  Reads only the two attributes #i2c_check_bus() uses, where
 *  #get_i2c_driver_info() also reads the bus name and the driver version and
 *  retains the adapter path.  Emits no report.
 *
 *  @param  busno  I2C bus number
 *  @return #Sysfs_Basic_I2C_Info, returned by value.  Either field is NULL if
 *          the attribute could not be read, which is the normal outcome for a
 *          bus with no adapter behind it.  Caller frees the contents using
 *          #free_sysfs_basic_i2c_info_contents().
 */
Sysfs_Basic_I2C_Info get_basic_i2c_info(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "busno=%d", busno);

   Sysfs_Basic_I2C_Info result = {NULL, NULL};
   char bus_path[40];
   g_snprintf(bus_path, 40, "/sys/bus/i2c/devices/i2c-%d", busno);
   char * adapter_path = sysfs_find_adapter(bus_path);
   if (adapter_path) {
      RPT_ATTR_TEXT(             -1, &result.adapter_class, adapter_path, "class");
      RPT_ATTR_REALPATH_BASENAME(-1, &result.driver,        adapter_path, "driver");
      free(adapter_path);   // not retained, unlike in get_i2c_driver_info()
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "driver=%s, adapter_class=%s",
         result.driver, result.adapter_class);
   return result;
}


void init_i2c_sysfs_base() {
   RTTI_ADD_FUNC(find_sysfs_drm_connector_name_by_edid);
   RTTI_ADD_FUNC(get_sysfs_drm_connector_names);
   RTTI_ADD_FUNC(get_sysfs_drm_connector_names_only);
   RTTI_ADD_FUNC(get_basic_i2c_info);
   RTTI_ADD_FUNC(search_all_businfo_records_by_connector_name);

   RTTI_ADD_FUNC(check_connector_reliability);
   RTTI_ADD_FUNC(check_sysfs_reliability);

   RTTI_ADD_FUNC(is_sysfs_reliable_for_connector);
   RTTI_ADD_FUNC(sysfs_connector_reports_disconnected);
   RTTI_ADD_FUNC(is_sysfs_reliable_for_driver);
   RTTI_ADD_FUNC(is_sysfs_reliable);

   RTTI_ADD_FUNC(sysfs_connector_directories_exist);
}
