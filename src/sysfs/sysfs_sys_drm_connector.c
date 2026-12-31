/** @file sysfs_sys_drm_connector.c
 *
 *  Query /sys file system for information on I2C devices
 */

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
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
/** \endcond */

#include "util/data_structures.h"
#include "util/debug_util.h"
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

#include "sysfs_sys_drm_connector.h"


static const DDCA_Trace_Group  TRACE_GROUP = DDCA_TRC_SYSFS;

//
//  *** Scan /sys by drm connector - uses struct Sys_Drm_Connector ***
//

// from query_sysenv_sysfs
// 9/28/2021 Requires hardening, testing on other than amdgpu, MST etc

GPtrArray * sys_drm_connectors = NULL;  // Sys_Drm_Connector

/* Guards sys_drm_connectors: the pointer, the array structure, and the
 * i2c_busno field of the instances in it.  The display watch thread rebuilds
 * and deletes from the array while API threads, and the per-bus threads that
 * i2c_check_bus_async() starts, search it.
 *
 * Recursive because the public functions here legitimately compose:
 * drop_sys_drm_connector_for_removed_bus() calls
 * remove_sys_drm_connector_by_busno() and get_sys_drm_connectors(), and
 * callers in other files hold the lock across calls to both.  The alternative,
 * the "caller must hold" internal variants used for all_i2c_buses_mutex in
 * base/i2c_bus_base.c, would have to be exported to serve those callers.
 *
 * Zero initialization in static storage is sufficient, as for GMutex.
 *
 * Note this serializes searching against rebuilding, but cannot protect a
 * Sys_Drm_Connector pointer after the finder that returned it has released
 * the lock: the display watch thread can then delete the instance or rebuild
 * the array, freeing it.  A caller must either hold the lock for as long as
 * it uses the pointer, or use a helper that copies the wanted field out under
 * the lock, such as find_drm_connector_name_by_busno(),
 * get_drm_connector_name_by_edid(), or sys_drm_get_busno_by_connector_name().
 */
GRecMutex sys_drm_connectors_mutex;

/* Select one of the three ways to drop a connector whose bus has gone away.
 * Set in ddc_common_init.c; neither set means the hybrid.
 * Delete-only wins if both are set.  See dw_drop_sys_drm_connector().
 */
#ifdef MAINTAINED_CONNECTOR_ARRAY
bool drm_connector_removal_delete_only  = false;
bool drm_connector_removal_rebuild_only = false;

/* Rebuild the connector array at the start of each hotplug handler pass, and
 * re-derive the deduced bus numbers.  On by default; turning it off restores
 * the behavior in which the array was refreshed only as a side effect of a
 * failed EDID match.
 */
bool refresh_connectors_on_hotplug = true;
#endif
bool all_drm_connectors_have_connector_id = false;

/** Frees a Sys_Drm_Connector instance
 *
 *  @param display  pointer to instance to free
 */
void free_sys_drm_connector(void * display) {
   bool debug = false;
   DBGMSF(debug, "Starting. display=%p", display);
   if (display) {
      Sys_Drm_Connector * disp = display;
      free(disp->connector_name);
      free(disp->connector_path);
      free(disp->name);
      // free(disp->dev);
      free(disp->ddc_dir_path);
      free(disp->base_name);
      free(disp->base_dev);
      free(disp->edid_bytes);
      free(disp->enabled);
      free(disp->status);
      free(disp);
   }
   DBGMSF(debug, "Done.");
}


/** Frees the persistent GPtrArray of #Sys_Drm_Connector instances pointed
 *  to by global sys_drm_connectors.
 */
void free_sys_drm_connectors() {
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   if (sys_drm_connectors)
      g_ptr_array_free(sys_drm_connectors, true);
   sys_drm_connectors = NULL;
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
}


/** Reports the contents of one #Sys_Drm_Connector instance
 *
 *  @param cur            pointer to instance
 *  @param detailed_edid  if false, show only edid summary
 *  @param depth          logical indentation depth
 */
void report_one_sys_drm_connector(Sys_Drm_Connector * cur, bool detailed_edid, int depth)
{
   int d0 = depth;
   int d1 = depth+1;

   rpt_vstring(d0, "Connector:    %s", cur->connector_name);
   rpt_vstring(d1, "i2c_busno:    %d%s", cur->i2c_busno,
         (cur->i2c_busno >= 0 && !cur->i2c_busno_from_driver) ? " (deduced)" : "");
   rpt_vstring(d1, "connector_id: %d", cur->connector_id);
   rpt_vstring(d1, "name:         %s", cur->name);
   // rpt_vstring(d1, "dev:          %s", cur->dev);
   rpt_vstring(d1, "enabled:      %s", cur->enabled);
   rpt_vstring(d1, "status:       %s", cur->status);

   if (cur->is_aux_channel) {
      rpt_vstring(d1, "ddc_i2c_busno: %d", cur->ddc_i2c_dev_i2c_busno);
      rpt_vstring(d1, "base_name:    %s", cur->base_name);
      rpt_vstring(d1, "base dev:     %s", cur->base_dev);
   }

   if (cur->edid_size > 0) {
      if (detailed_edid) {
         rpt_label(d1,   "edid:");
         rpt_hex_dump(cur->edid_bytes, cur->edid_size, d1);
      }
      else {
         Parsed_Edid * edid = create_parsed_edid(cur->edid_bytes);
         if (edid) {
            rpt_vstring(d1, "edid:        %s, %s, %s",
                  edid->mfg_id, edid->model_name, edid->serial_ascii);
            free_parsed_edid(edid);
         }
         else
            rpt_label(d1, "edid:              invalid");
      }
   }
   else
      rpt_label(d1,      "edid:         None");
}


/** Returns a #Sys_Drm_Connector object for a single connector directory of
 *  /sys/class/drm.  It reads the directory itself instead of using the
 *  #sys_drm_connectors array.
 *
 *  @param  connector_name   e.g. card2-DP-3
 *  @param  depth            logical indentation depth, output connector report if >= 0
 *  @return Sys_Drm_Connector object for the connector
 */
Sys_Drm_Connector * get_drm_connector(const char * fn, int depth) {
   return one_drm_connector0("/sys/class/drm", fn, depth);
}


/** Scans a single connector directory of /sys/class/drm.
 *
 *  Has typedef Dir_Foreach_Func
 */
void one_drm_connector(
      const char *  dirname,      // /sys/class/drm
      const char *  fn,           // e.g. card0-DP-1
      void *        accumulator,
      int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dirname=%s, fn=%s, depth=%d", dirname, fn, depth);

   Sys_Drm_Connector * cur = one_drm_connector0(dirname, fn, depth);
   GPtrArray * drm_displays = accumulator;
   if (cur)
      g_ptr_array_add(drm_displays, cur);

   DBGTRC_DONE(debug, TRACE_GROUP, "");
}


// simplified variant
Sys_Drm_Connector * one_drm_connector0(
      const char *  dirname,      // /sys/class/drm
      const char *  fn,           // e.g. card0-DP-1
      int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dirname=%s, fn=%s, depth=%d", dirname, fn, depth);
   int d0 = depth;
   if (depth < 0 && (IS_DBGTRC(debug, TRACE_GROUP)))
      d0 = 2;

   bool resolves = true;
#ifdef ISSUE_641
   // See the ISSUE_641 comment block in sysfs_base.c.  Building a
   // Sys_Drm_Connector for an entry that does not resolve would add a record
   // whose every attribute read failed, so leave cur NULL and let the caller
   // omit it.
   resolves = RPT_ATTR_NOTE_SUBDIR(d0, NULL, dirname, fn);
#endif
   Sys_Drm_Connector * cur = NULL;
   if (resolves) {
      cur = calloc(1, sizeof(Sys_Drm_Connector));
      cur->i2c_busno = -1;      // 0 is valid bus number
      cur->ddc_i2c_dev_i2c_busno = -1;
      cur->connector_id = -1;
      cur->connector_name = g_strdup(fn);   // e.g. card0-DP-1
      RPT_ATTR_INT(     d0, &cur->connector_id, dirname, fn, "connector_id");
      RPT_ATTR_REALPATH(d0, &cur->connector_path, dirname, fn);

      GByteArray * edid_byte_array = NULL;
      POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_PATH(cur->connector_path);
      RPT_ATTR_EDID(d0, &edid_byte_array, dirname, fn, "edid");   // e.g. /sys/class/drm/card0-DP-1/edid
      // DBGMSG("edid_byte_array=%p", (void*)edid_byte_array);
      if (edid_byte_array) {
        cur->edid_size = edid_byte_array->len;
        cur->edid_bytes = g_byte_array_free(edid_byte_array, false);
        // DBGMSG("Setting cur->edid_bytes = %p", (void*)cur->edid_bytes);
      }

      Connector_Bus_Numbers * cbn = calloc(1, sizeof(Connector_Bus_Numbers));
      get_connector_bus_numbers(dirname, fn, cbn);
      cur->ddc_i2c_dev_i2c_busno = cbn->ddc_i2c_dev_i2c_busno;
      cur->i2c_busno = cbn->i2c_busno;
      cur->i2c_busno_from_driver = (cbn->i2c_busno >= 0);
      // QUESTION: Is unconditionally overwriting connector_id the right thing
      // to do?  It was read from the connector_id attribute above.
      // get_connector_bus_numbers() reads the same attribute, or sets -1 if it
      // cannot, so the value is the same unless the attribute is unreadable.
      // The basic variant, one_basic_drm_connector0() in
      // sysfs_basic_drm_connector.c, copies cbn->connector_id only if its own
      // connector_id is < 0.
      cur->connector_id = cbn->connector_id;
      free_connector_bus_numbers(cbn);
      POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_NAME(fn);
      RPT_ATTR_TEXT(d0, &cur->enabled, dirname, fn, "enabled");   // e.g. /sys/class/drm/card0-DP-1/enabled
      RPT_ATTR_TEXT(d0, &cur->status,  dirname, fn, "status"); // e.g. /sys/class/drm/card0-DP-1/status

      if (depth >= 0)
         rpt_nl();
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "Returning: %p", (void*) cur);
   return cur;
}


/** Collects information from all connector subdirectories of /sys/class/drm,
 *  optionally emitting a report.
 *
 *  @param  depth  logical indentation depth, if < 0 do not emit report
 *  @return array of #Sys_Drm_Connector structs, one for each connector found
 *
 *  Returns GPtrArray with 0 entries if no DRM displays found
 *
 *  Also sets global #sys_drm_connectors
 */
GPtrArray * scan_sys_drm_connectors(int depth) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "depth=%d", depth);
   if (depth < 0 && (IS_DBGTRC(debug, TRACE_GROUP)))
      depth = 1;

   GPtrArray * sys_drm_connectors = g_ptr_array_new_with_free_func(free_sys_drm_connector);
   dir_filtered_ordered_foreach(
         "/sys/class/drm",
         is_drm_connector,      // filter function
         NULL,                  // ordering function
         one_drm_connector,
         sys_drm_connectors,    // accumulator, GPtrArray *
         depth);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "size of sys_drm_connectors: %d", sys_drm_connectors->len);
   return sys_drm_connectors;
}


/** Gets the value of global #sys_drm_connectors.
 *
 *  @param   rescan free the existing data structure
 *  @return  pointer to array of #Sys_Drm_Connector structs,
 *           one for each connector found
 *
 *  If sys_drm_connectors == NULL or rescan was set,
 *  scan the /sys/class/drm/<connector> directories
 */
GPtrArray* get_sys_drm_connectors(bool rescan) {
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   if (sys_drm_connectors && rescan) {
      g_ptr_array_free(sys_drm_connectors, true);
      sys_drm_connectors = NULL;
   }
   if (!sys_drm_connectors)
      sys_drm_connectors = scan_sys_drm_connectors(-1);
   GPtrArray * result = sys_drm_connectors;
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   return result;
}


static gint
sort_sys_drm_connectors (gconstpointer a, gconstpointer b)
{
  const Sys_Drm_Connector *entry1 = *((Sys_Drm_Connector **) a);
  const Sys_Drm_Connector *entry2 = *((Sys_Drm_Connector **) b);

  return  sys_drm_connector_name_cmp0(entry1->connector_name, entry2->connector_name);
}


/** Reports the contents of the array of #Sys_Drm_Connector instances
 *  pointed to by global #sys_drm_connectors. If global #sys_drm_connectors
 *  is NULL, scan the /sys/class/drm/<connecter> tree.
 *
 *  @param verbose  if true, show full edid information
 *  @param depth    logical indentation depth
 */
void report_sys_drm_connectors(bool verbose, int depth) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "depth=%d", depth);
   int d0 = depth;
   int d1 = depth+1;
   rpt_nl();
   rpt_label(d0, "Display connectors reported by /sys:");
   // Not locked.  Both callers are diagnostic -- the internal error dump in
   // ddc_displays.c and the sysenv probe -- and this sorts the array, so
   // locking it would mean blocking the watch thread for a report.
   GPtrArray * displays = get_sys_drm_connectors(/*rescan=*/ false);
   if (!displays || displays->len == 0) {
      rpt_label(d1, "None");
   }
   else {
      g_ptr_array_sort(displays, sort_sys_drm_connectors);
      for (int ndx = 0; ndx < displays->len; ndx++) {
         Sys_Drm_Connector * cur = g_ptr_array_index(displays, ndx);
         report_one_sys_drm_connector(cur, verbose, depth);
         rpt_nl();
      }
   }
   DBGTRC_DONE(debug, TRACE_GROUP, "");
}


// TODO: Create version that directly examines each connector directory

bool all_sys_drm_connectors_have_connector_id(bool rescan) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "rescan=%s", SBOOL(rescan));
   // Not locked: the only caller is ddc_common_init.c, during initialization,
   // before any thread that could modify the array exists.
   GPtrArray * connectors = get_sys_drm_connectors(rescan);
   bool result = true;
   for (int ndx = 0; ndx < connectors->len; ndx++) {
      Sys_Drm_Connector * conn = g_ptr_array_index(connectors, ndx);
      if (conn->connector_id < 0)
         result = false;
   }
   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, result, "");
   return result;
}


Bit_Set_256 buses_having_edid_from_sys_drm_connectors(bool rescan) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "rescan=%s", SBOOL(rescan));
   // Not locked: no callers.  Add the lock if one appears on a thread that
   // runs alongside display watch.
   GPtrArray * connectors = get_sys_drm_connectors(rescan);
   Bit_Set_256 result = EMPTY_BIT_SET_256;
   for (int ndx = 0; ndx < connectors->len; ndx++) {
      Sys_Drm_Connector * conn = g_ptr_array_index(connectors, ndx);
      if (conn->edid_bytes && conn->i2c_busno >= 0)
         result = bs256_insert(result, conn->i2c_busno);
   }
   DBGTRC_DONE(debug, DDCA_TRC_NONE, "Returning: %s", bs256_to_string_decimal_t(result, "", ","));
   return result;
}


/* The finders below return a pointer into sys_drm_connectors, valid only while
 * sys_drm_connectors_mutex is held.  See the note in the header.
 */

/** Find a #Sys_Drm_Connector instance using one of the I2C bus number,
 *  EDID value, or DRM connector name.
 *
 *  @param  busno   I2C bus number
 *  @param  edid    pointer to 128 byte EDID
 *  @param  connector_name  e.g. card0-HDMI-A-1
 *
 *  Scans /sys/class/drm if global #sys_class_drm not already set
 */
Sys_Drm_Connector *
find_sys_drm_connector(int busno, Byte * edid, const char * connector_name) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d, edid=%p, connector_name=%s",
                                        busno, (void*)edid, connector_name);
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   GPTRARRAY(Sys_Drm_Connector) * connectors = get_sys_drm_connectors(/*rescan=*/ false);
   assert(connectors);
   Sys_Drm_Connector * result = NULL;
   for (int ndx = 0; ndx < connectors->len; ndx++) {
      Sys_Drm_Connector * cur = g_ptr_array_index(connectors, ndx);
      // DBGMSG("cur->busno = %d", cur->i2c_busno);
      if (busno >= 0 && cur->i2c_busno == busno) {
         DBGTRC(debug, DDCA_TRC_NONE, "Matched by bus number");
         result = cur;
         break;
      }
      if (edid && cur->edid_size >= 128 && (memcmp(edid, cur->edid_bytes,128) == 0)) {
         DBGTRC(debug, DDCA_TRC_NONE, "Matched by edid");
         result = cur;
         break;
      }
      if (connector_name && streq(connector_name, cur->connector_name)) {
         DBGTRC(debug, DDCA_TRC_NONE, "Matched by connector_name");
         result = cur;
         break;
      }
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p", (void*) result);
   return result;
}


/** Searches for a Sys_Drm_Connector instance by DRM card and connector id.
 *
 *  A connector id is a DRM object id, unique only within one card, so with
 *  more than one card the id alone can name connectors on several.  The card
 *  is matched against the start of the connector name, e.g. card1-DP-1.
 *
 *  @param  card_name     DRM card, e.g. "card1", or NULL to match any card
 *  @param  connector_id  connector id on that card
 *  @return pointer to instance, NULL if not found
 */
Sys_Drm_Connector *
find_sys_drm_connector_by_connector_id(const char * card_name, int connector_id) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "card_name=%s, connector_id=%d", card_name, connector_id);
   char * card_prefix = (card_name) ? g_strdup_printf("%s-", card_name) : NULL;
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   GPtrArray * connectors = get_sys_drm_connectors(/*rescan=*/ false);
   assert(connectors);
   Sys_Drm_Connector * result = NULL;
   for (int ndx = 0; ndx < connectors->len; ndx++) {
      Sys_Drm_Connector * cur = g_ptr_array_index(connectors, ndx);
      // A connector whose driver does not publish connector_id is skipped rather
      // than ending the search: with cards on different drivers, a later card
      // can publish ids although an earlier one does not.
      if (cur->connector_id < 0)
         continue;
      if (cur->connector_id == connector_id &&
          (!card_prefix || str_starts_with(cur->connector_name, card_prefix)))
      {
         DBGTRC(debug, DDCA_TRC_NONE, "Matched");
         result = cur;
         break;
      }
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   g_free(card_prefix);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p", (void*) result);
   return result;
}


Sys_Drm_Connector *
find_sys_drm_connector_by_connector_identifier(Drm_Connector_Identifier dci) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "dci = %s",  dci_repr_t(dci));
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   GPtrArray * connectors = get_sys_drm_connectors(/*rescan=*/ false);
   assert(connectors);
   Sys_Drm_Connector * result = NULL;
   for (int ndx = 0; ndx < connectors->len; ndx++) {
      Sys_Drm_Connector * cur = g_ptr_array_index(connectors, ndx);
      Drm_Connector_Identifier cur_dci = parse_sys_drm_connector_name(cur->connector_name);
      if (dci_eq(dci, cur_dci)) {
         result = cur;
         break;
      }
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p", (void*) result);
   return result;
}


int sys_drm_get_busno_by_connector_name(const char * connector_name) {
   int result = -1;
   // The lock is held across the search and the field read.  The pointer a
   // finder returns is only valid while it is held: a bus removal can free
   // the instance, and a rebuild frees every instance.
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   Sys_Drm_Connector * sdc = find_sys_drm_connector(-1, NULL, connector_name);
   if (sdc)
      result = sdc->i2c_busno;
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   return result;
}


/** Searches for a Sys_Drm_Connector instance by I2C bus number.
 *
 *  @param  busno  I2C bus number
 *  @return pointer to instance, NULL if not found
 */
Sys_Drm_Connector *
find_sys_drm_connector_by_busno(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d", busno);
   Sys_Drm_Connector * result = find_sys_drm_connector(busno, NULL, NULL);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p: %s",
         result, (result) ? result->connector_name : "NOT FOUND");
   return result;
}


#ifdef MAINTAINED_CONNECTOR_ARRAY
/* Parked with the persistent connector array.  These drop a connector when its
 * bus disappears, which only matters for an array that outlives detection: the
 * snapshot is discarded before any bus removal could be seen.
 *
 * Never executed on hardware.  No driver tested removes an i2c bus -- see the
 * remark on drop_sys_drm_connector_for_removed_bus() -- so the coverage is the
 * unit tests in src/unit_tests/sysfs/test_sysfs_sys_drm_connector.c.
 */
/** Removes the #Sys_Drm_Connector instance for an I2C bus number, if any,
 *  from the persistent array pointed to by global sys_drm_connectors.
 *
 *  Called when an I2C bus disappears.  The bus device node exists only for as
 *  long as the card connector the driver attached it to, so a bus that is gone
 *  implies its connector is gone as well.  Dropping the instance here keeps the
 *  cached array in step with sysfs without the cost of a full rescan.
 *
 *  Does nothing if the array has not been created, and does not create it.
 *
 *  @param  busno  I2C bus number
 *  @return true if an instance was removed, false if none named that bus
 */
bool
remove_sys_drm_connector_by_busno(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d", busno);
   bool removed = false;
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   if (sys_drm_connectors) {
      for (int ndx = 0; ndx < sys_drm_connectors->len; ndx++) {
         Sys_Drm_Connector * cur = g_ptr_array_index(sys_drm_connectors, ndx);
         if (cur->i2c_busno == busno) {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_I2C, "Removing connector %s", cur->connector_name);
            // the array owns its elements, g_ptr_array_remove_index() frees this one
            g_ptr_array_remove_index(sys_drm_connectors, ndx);
            removed = true;
            break;
         }
      }
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_BOOL(debug, DDCA_TRC_I2C, removed, "busno=%d", busno);
   return removed;
}


/** Alternative to #remove_sys_drm_connector_by_busno() that discards the
 *  entire array and rebuilds it from sysfs, rather than deleting the one
 *  instance that names the removed bus.
 *
 *  The result is whatever sysfs currently reports, so a connector that the
 *  driver has in fact retained survives the call.  Two costs come with that:
 *  the whole /sys/class/drm tree is walked and every EDID reparsed, and any
 *  i2c_busno this program deduced rather than read from sysfs is discarded,
 *  for every connector and not just the removed one.
 *
 *  Compared with #remove_sys_drm_connector_by_busno():
 *  - The rebuild does not depend on knowing the bus number.  The delete finds
 *    the instance by i2c_busno, which is -1 unless the driver published the
 *    bus/connector mapping or this program deduced it (nvidia publishes none),
 *    so there it can silently leave the stale instance in place.  The rebuild
 *    drops it regardless, since its connector directory is gone from sysfs.
 *  - The rebuild discards every deduced i2c_busno, which on nvidia is the
 *    entire mapping, so later lookups fall back to an EDID search.  The
 *    delete touches only the one instance.
 *  - The rebuild reports what sysfs says; the delete removes unconditionally
 *    because the bus went away.  Where they differ, the rebuild is right.
 *  - Cost does not decide it: on an i915 machine with 7 connectors, all
 *    syscalls under /sys/class/drm for a detect run totaled about 1.5 ms.
 *    But a driver whose status read forces a detect probe would make the
 *    walk slower, and an unplug removing several buses rebuilds once per bus.
 *  #drop_sys_drm_connector_for_removed_bus() combines the two.
 *
 *  @param  busno  I2C bus number of the removed bus
 *  @return true if no connector names that bus once the rebuild is done
 *          and one did before, false otherwise
 */
bool
recreate_sys_drm_connectors_after_bus_removal(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d", busno);
   bool removed = false;
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   if (sys_drm_connectors) {
      bool existed = (find_sys_drm_connector_by_busno(busno) != NULL);
      get_sys_drm_connectors(/*rescan=*/ true);
      removed = existed && !find_sys_drm_connector_by_busno(busno);
      if (existed && !removed)
         DBGTRC_NOPREFIX(debug, DDCA_TRC_I2C,
               "sysfs still reports a connector for bus %d", busno);
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_BOOL(debug, DDCA_TRC_I2C, removed, "busno=%d", busno);
   return removed;
}


/** Drops the #Sys_Drm_Connector for a bus that no longer exists, combining
 *  #remove_sys_drm_connector_by_busno() and
 *  #recreate_sys_drm_connectors_after_bus_removal().
 *
 *  Deleting the one instance that names the bus is tried first.  It succeeds
 *  only if i2c_busno is known for that connector, which is to say only if the
 *  driver published the bus/connector mapping or this program deduced it.
 *  Failing to find it is therefore not an ordinary miss, it is the signal that
 *  the mapping was never established, and in that case sysfs is the only thing
 *  that can identify the connector that went away.  So the array is rebuilt.
 *
 *  Taking the branches in this order keeps the deduced i2c_busno of every
 *  other connector in the common case, since a rebuild discards all of them,
 *  and still drops the connector on a driver that publishes no mapping at all.
 *
 *  A bus that never had a connector also reaches the rebuild, having nothing
 *  to find.  That costs a walk of /sys/class/drm and changes nothing.
 *
 *  @remark
 *  This whole path is defensive, and has never executed on hardware.  It runs
 *  only when an I2C bus disappears, and on both drivers tested no bus ever did:
 *
 *    i915  (two machines)  13 buses held constant through a monitor unplug and
 *                          a dock removed, reinserted, and moved to another port
 *    nvidia                7 buses held constant through an MST hub inserted
 *                          and removed, and a display moved card -> hub -> card
 *
 *  Both fix their set of i2c adapters when the driver initializes and never
 *  unregister one; only the EDID comes and goes.  The set is not per connector
 *  and does not track them: on the nvidia machine it stayed at seven adapters
 *  while connectors grew from six to ten, and /dev/i2c-0..11 was identical with
 *  no hub attached, with a hub attached, and with a display connected to that
 *  hub.  So bs_attached_buses_removed was empty every time, and
 *  dw_hotplug_change_handler() never entered the branch that calls this.
 *
 *  What keeps the cached array correct on those drivers is instead the rebuild
 *  at the top of dw_hotplug_change_handler().  Reaching this code would need an
 *  adapter that genuinely unregisters: a USB display adapter, a Thunderbolt
 *  eGPU, or a driver unload.  Coverage therefore comes from the unit tests in
 *  src/unit_tests/sysfs/test_sysfs_sys_drm_connector.c, which exercise both
 *  branches against a fabricated array.  Treat any change here as unverified
 *  by hardware.
 *
 *  @param  busno  I2C bus number of the removed bus
 *  @return true if an instance was dropped, false if not
 */
bool
drop_sys_drm_connector_for_removed_bus(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d", busno);
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   bool removed = remove_sys_drm_connector_by_busno(busno);
   if (!removed && sys_drm_connectors) {
      // i2c_busno was never established for the connector on this bus.
      // Note that the return value of
      // recreate_sys_drm_connectors_after_bus_removal() cannot be used here:
      // it reports whether a connector naming the bus went away, and we are
      // in this branch precisely because none names it.  Compare lengths.
      guint before = sys_drm_connectors->len;
      DBGTRC_NOPREFIX(debug, DDCA_TRC_I2C,
            "No connector names bus %d, rebuilding from sysfs", busno);
      get_sys_drm_connectors(/*rescan=*/ true);
      removed = sys_drm_connectors && sys_drm_connectors->len < before;
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_BOOL(debug, DDCA_TRC_I2C, removed, "busno=%d", busno);
   return removed;
}


#endif




/** If the display has an open-source conformant driver,
 *  returns the connector name.
 *
 *  If the display has a DRM driver that doesn't conform
 *  to the standard (I'm looking at you, Nvidia), or it
 *  is not a DRM driver, returns NULL.
 *
 *  @param busno
 *  @return connector name, caller must free
 */
char * find_drm_connector_name_by_busno(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "busno = %d", busno);
   char * result = NULL;
   // The lock is held across the search and the field read.  The pointer a
   // finder returns is only valid while it is held: a bus removal can free
   // the instance, and a rebuild frees every instance.
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   Sys_Drm_Connector * drm_connector = find_sys_drm_connector_by_busno(busno);
   if (drm_connector) {
      result = g_strdup(drm_connector->connector_name);
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_STRING(debug, TRACE_GROUP, result, "");
   return result;
}


/** Searches for a Sys_Drm_Connector instance by EDID.
 *
 *  @param  raw_edid  pointer to 128 byte EDID value
 *  @return pointer to instance, NULL if not found
 */
Sys_Drm_Connector * find_sys_drm_connector_by_edid(Byte * raw_edid) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "edid=%p", (void*) raw_edid);
   Sys_Drm_Connector * result = find_sys_drm_connector(-1, raw_edid, NULL);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p", (void*) result);
   return result;
}


/** Gets the DRM connector name, e.g. card0-DP-3, using the EDID.
 *
 *  @param  edid_bytes  pointer to 128 byte EDID
 *  @return connector name, NULL if not found
 */
char * get_drm_connector_name_by_edid(Byte * edid_bytes) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "Finding connector by EDID...");
   char * result = NULL;
   // The lock is held across the search and the field read.  The pointer a
   // finder returns is only valid while it is held: a bus removal can free
   // the instance, and a rebuild frees every instance.
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   Sys_Drm_Connector * connector_rec = find_sys_drm_connector_by_edid(edid_bytes);
   if (connector_rec) {
      result = g_strdup(connector_rec->connector_name);
   }
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_STRING(debug, TRACE_GROUP, result, "");
   return result;
}


/** Returns the name of the DRM connector having a given card and connector id.
 *
 *  @param  card_name     DRM card, e.g. "card1", or NULL to match any card
 *  @param  connector_id  DRM connector id, unique only within its card
 *  @return connector name, caller must free; NULL if not found
 *
 *  @remark
 *  Exists so that callers needing only the name never hold a
 *  #Sys_Drm_Connector pointer of their own.  The name is copied while the
 *  lock is held, so what comes back cannot be freed underneath the caller.
 */
char * get_drm_connector_name_by_connector_id(const char * card_name, int connector_id) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "card_name=%s, connector_id=%d", card_name, connector_id);
   char * result = NULL;
   g_rec_mutex_lock(&sys_drm_connectors_mutex);
   Sys_Drm_Connector * connector_rec = find_sys_drm_connector_by_connector_id(card_name, connector_id);
   if (connector_rec)
      result = g_strdup(connector_rec->connector_name);
   g_rec_mutex_unlock(&sys_drm_connectors_mutex);
   DBGTRC_RET_STRING(debug, TRACE_GROUP, result, "");
   return result;
}


/** Searches for a Sys_Drm_Connector instance by the connector name
 *
 *  @param  connector name
 *  @return pointer to instance, NULL if not found
 */
Sys_Drm_Connector * find_sys_drm_connector_by_connector_name(const char * name) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "name=|%s|", name);
   Sys_Drm_Connector * result = find_sys_drm_connector(-1, NULL, name);
   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %p", (void*) result);
   return result;
}

//
// End of Sys_Drm_Connector section
//



//
// *** DRM Checks ***
//


#ifdef INVALID
// adapter_path and adapter_class not set for nvidia driver

/** Uses the Sys_I2C_Info array to get a list of all video adapters
 *  and checks if each supports DRM.
 *
 *  @param rescan  always recreate the Sys_I2C_Info array
 *  @return true if all display adapters support DRM, false if not
 */
bool all_sysfs_i2c_info_drm(bool rescan) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "rescan=%s", SBOOL(rescan));
   bool result = false;
   GPtrArray* all_info = get_all_sysfs_i2c_info(rescan, -1);
   GPtrArray* adapter_paths = g_ptr_array_sized_new(4);
   g_ptr_array_set_free_func(adapter_paths, g_free);
   if (all_info->len > 0) {
      for (int ndx = 0; ndx < all_info->len; ndx++) {
         Sysfs_I2C_Info * info = g_ptr_array_index(all_info, ndx);
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "busno=%d, adapter_class=%s, adapter_path=%s",
               info->busno, info->adapter_class, info->adapter_path);
         if (str_starts_with(info->adapter_class, "0x03")) {
               g_ptr_array_add(adapter_paths, info->adapter_path);
         }
      }
      result = all_video_adapters_support_drm_using_drm_api(adapter_paths);
   }
   g_ptr_array_free(adapter_paths, false);
   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, result, "");
   return result;
}
#endif






#ifdef WRONG
// directory drm always exists, need to check if it has connector nodes

/** Checks that all video devices have DRM drivers.
 *
 *  @return true/false
 */
bool i2c_all_video_devices_drm() {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "");

   GPtrArray * video_devices = get_sys_video_devices();
   bool all_devices_drm = true;
   for (int ndx = 0; ndx < video_devices->len; ndx++) {
      char * device_path = g_ptr_array_index(video_devices, ndx);
      int d = IS_DBGTRC(debug,DDCA_TRC_NONE) ? 1 : -1;
      bool found_drm = RPT_ATTR_SINGLE_SUBDIR(d, NULL, fn_equal, "drm", device_path);
      if (!found_drm) {
         all_devices_drm = false;
         break;
      }
   }
   g_ptr_array_free(video_devices, true);

   DBGTRC_RET_BOOL(debug, TRACE_GROUP, all_devices_drm, "");
   return all_devices_drm;
}
#endif


#ifdef UNUSED
/** If possible, determines the drm connector for an I2C bus number.
 *  If insufficient fields exist in sysfs to do this with absolute
 *  assurance, EDID comparison is used.
 *
 *  Fields drm_connector_name and drm_connector_found_by are set.
 *  If the drm connector cannot be determined, drm_connector_found_by
 *  is set to DRM_CONNECTOR_NOT_FOUND.
 *
 *  @param businfo   I2C_Bus_Info record
 *  @return pointer to Sys_Drm_Connector instance
 */
Sys_Drm_Connector * i2c_check_businfo_connector(I2C_Bus_Info * businfo) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "Checking I2C_Bus_Info for /dev/i2c-%d", businfo->busno);
   businfo->drm_connector_found_by = DRM_CONNECTOR_NOT_FOUND;
   Sys_Drm_Connector * drm_connector = find_sys_drm_connector_by_busno(businfo->busno);
   if (drm_connector) {
     businfo->drm_connector_found_by = DRM_CONNECTOR_FOUND_BY_BUSNO;
     businfo->drm_connector_name = g_strdup(drm_connector->connector_name);
     businfo->drm_connector_id = drm_connector->connector_id;
   }
   else if (businfo->edid) {
     drm_connector = find_sys_drm_connector_by_edid(businfo->edid->bytes);
     if (drm_connector) {
        businfo->drm_connector_name = g_strdup(drm_connector->connector_name);
        businfo->drm_connector_found_by = DRM_CONNECTOR_FOUND_BY_EDID;
        businfo->drm_connector_id = drm_connector->connector_id;
     }
   }
   businfo->flags |= I2C_BUS_DRM_CONNECTOR_CHECKED;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Final businfo flags: %s", i2c_interpret_bus_flags_t(businfo->flags));
   if (businfo->drm_connector_name)
      DBGTRC_DONE(debug, TRACE_GROUP, "Returning: SYS_Drm_Connector for %s", businfo->drm_connector_name);
   else
      DBGTRC_RET_STRING(debug, TRACE_GROUP, NULL, "");
   return drm_connector;
}
#endif



/** Module initialization */
void init_sysfs_sys_drm_connector() {

   // Sys_Drm_Connector
   RTTI_ADD_FUNC(one_drm_connector);
   RTTI_ADD_FUNC(scan_sys_drm_connectors);
   RTTI_ADD_FUNC(report_sys_drm_connectors);
   RTTI_ADD_FUNC(find_sys_drm_connector_by_busno);
#ifdef MAINTAINED_CONNECTOR_ARRAY
   RTTI_ADD_FUNC(remove_sys_drm_connector_by_busno);
   RTTI_ADD_FUNC(recreate_sys_drm_connectors_after_bus_removal);
   RTTI_ADD_FUNC(drop_sys_drm_connector_for_removed_bus);
#endif
   RTTI_ADD_FUNC(find_sys_drm_connector_by_connector_identifier);
   RTTI_ADD_FUNC(find_sys_drm_connector_by_connector_id);
   RTTI_ADD_FUNC(find_sys_drm_connector_by_edid);
   RTTI_ADD_FUNC(find_sys_drm_connector);
   RTTI_ADD_FUNC(find_drm_connector_name_by_busno);
   RTTI_ADD_FUNC(get_drm_connector_name_by_connector_id);
}


#ifdef FOR_FUTURE_USE

Connector_Busno_Dref_Table * cbd_table = NULL;

void gdestroy_cbd(void * data) {
   Connector_Busno_Dref * cbd = data;
   free(cbd->connector);
}


Connector_Busno_Dref_Table * create_connector_busnfo_dref_table() {
   Connector_Busno_Dref_Table * cbdt = g_ptr_array_new_with_free_func(gdestroy_cbd);
   return cbdt;
}

Connector_Busno_Dref * new_cbd(const char * connector, int busno) {
   Connector_Busno_Dref * cbd = calloc(1, sizeof(Connector_Busno_Dref));
   cbd->connector = g_strdup(connector);
   cbd->busno = busno;
   return cbd;
}


Connector_Busno_Dref * new_cbd0(int busno) {
   Connector_Busno_Dref * cbd = calloc(1, sizeof(Connector_Busno_Dref));
   cbd->busno = busno;
   return cbd;
}

Connector_Busno_Dref * get_cbd_by_connector(const char * connector) {
   Connector_Busno_Dref * result = NULL;
   assert(cbd_table);
   for (int ndx = 0; ndx < cbd_table->len; ndx++) {
      Connector_Busno_Dref * cur = g_ptr_array_index(cbd_table, ndx);
      if (streq(connector, cur->connector)) {
         result = cur;
         break;
      }
   }
   return result;
}


// how to handle secondary busno's
Connector_Busno_Dref * get_cbd_by_busno(int busno) {
   Connector_Busno_Dref * result = NULL;
   assert(cbd_table);
   for (int ndx = 0; ndx < cbd_table->len; ndx++) {
      Connector_Busno_Dref * cur = g_ptr_array_index(cbd_table, ndx);
      if ( cur->busno == busno) {
         result = cur;
         break;
      }
   }
   return result;
}
// if dref != NULL, replaces, if NULL, just erases
void set_cbd_connector(Connector_Busno_Dref * cbd, Display_Ref * dref) {
   cbd->dref = dref;
}

void dbgrpt_cbd_table(Connector_Busno_Dref_Table * cbd_table, int depth) {
   rpt_structure_loc("cbd_table", cbd_table, depth);
   int d0 = depth;
   int d1 = depth+1;
   for (int ndx =  0; ndx < cbd_table->len; ndx++) {
      Connector_Busno_Dref* cur = g_ptr_array_index(cbd_table, ndx);
      rpt_structure_loc("Connector_Busno_Dref", cur, d0);
      rpt_vstring(d1, "connector:     %s", cur->connector);
      rpt_vstring(d1, "busno:         %s", cur->busno);
      rpt_vstring(d1, "dref:          %s", (cur->dref) ? dref_repr_t(cur->dref) : "NULL");

   }
}
#endif


