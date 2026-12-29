/** @file sysfs_simple.c
 *
 *  Answers simple questions about an I2C bus from sysfs, given only its bus
 *  number: its name, its driver, its class, and whether it can be dismissed
 *  without opening it.
 *
 *  These are queries normal ddcutil operation makes, as opposed to the
 *  exploratory collection and reporting in sysfs_i2c_info.c and
 *  sysfs_i2c_sys_info.c.  The sysfs traversal primitives they are built on --
 *  sysfs_find_adapter(), find_adapter_and_get_driver() -- remain in
 *  sysfs_base.c, which serves callers throughout the sysfs directory.
 */

// Copyright (C) 2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"
#include "base/parms.h"

#include <glib-2.0/glib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "util/debug_util.h"
#include "util/file_util.h"
#include "util/sysfs_filter_functions.h"
#include "util/string_util.h"
#include "util/sysfs_util.h"
#include "util/i2c_util.h"
#include "util/drm_card_connector_util.h"

#include "base/core.h"
#include "base/rtti.h"

#include "sysfs_simple.h"

static const DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_SYSFS;

//
// Connector_Bus_Numbers functions

// Extract bus numbers, connetor_id, and name from card-connector directories
//

void dbgrpt_connector_bus_numbers(Connector_Bus_Numbers * cbn, int depth) {
   rpt_structure_loc("Connector_Bus_Numbers", cbn, depth);
   int d1 = depth+1;
   rpt_vstring(d1, "i2c_busno:    %d", cbn->i2c_busno);
   rpt_vstring(d1, "ddc_i2c_busno: %d", cbn->ddc_i2c_dev_i2c_busno);
   rpt_vstring(d1, "connector_id: %d", cbn->connector_id);
   rpt_vstring(d1, "name:         %s", cbn->name);
}


void free_connector_bus_numbers(Connector_Bus_Numbers * cbn) {
   free(cbn->name);
   free(cbn);
}


/*
  claude analysis of sysfs drm connector attributes that identify the /dev/i2c-N bus,
  by driver, including DP MST and the name attributes (2026-10-18, revised 2026-10-21)

Surveyed live on banner (i915; MST hub attached 2026-10-20), darksand (amdgpu
+ mgag200; MST hub attached 2026-10-19) and ritter (i915 + nvidia proprietary
580.178.04; MST hub attached 2026-10-19).  The same hub moved between them.

Two ways a connector names its bus:
  - ddc      symlink to the i2c adapter; N is also in ddc/i2c-dev/i2c-N/
  - i2c-N    subdirectory of the connector itself (DP SST only), containing
             i2c-N/i2c-dev/i2c-N

Not separate routes:
  - drm_dp_aux0/device is a link back to the connector (-> ../../cardN-DP-M),
    so drm_dp_aux0/device/ddc is the same file as ddc.  drm_dp_aux0 itself has
    only dev, name, power, subsystem, uevent -- no bus number.  Its name
    attribute is the useful part (see below).
  - There is no ddc_i2c-dev attribute.  That name is ddcutil's
    ddc_i2c_dev_name / ddc_i2c_dev_dev fields (src/sysfs/sysfs_i2c_sys_info.c),
    read from ddc/i2c-dev/<N>/name and dev.

Driver / connector    ddc symlink                       i2c-N subdir          drm_dp_aux*
--------------------  --------------------------------  --------------------  -----------
i915, DP              ddc -> i2c-6 (connector's child)  yes, SAME N as ddc    yes
i915, HDMI            ddc -> ../../../i2c-2 (PCI child, no                    no
                      GMBUS)
i915, DP MST          none                              none                  yes
  (downstream ports
  of the hub)
amdgpu, DP            ddc -> ../../../i2c-3             yes, DIFFERENT N      yes
amdgpu, DP MST        none                              none                  yes
  (downstream ports
  of the hub)
amdgpu, HDMI/DVI      ddc -> ../../../i2c-N             no                    no
mgag200, VGA          ddc -> ../../../i2c-0             no                    no
nvidia (proprietary)  none                              none                  none
nvidia, DP MST        none                              none                  none
  (downstream ports
  of the hub)

MST i2c adapter (the bus for a display behind the hub):
  i915     yes, "DPMST", child of the PCI device        banner i2c-9, i2c-10
                                                        (one per connected port)
  amdgpu   yes, "DPMST", child of the PCI device        darksand i2c-7, i2c-8
                                                        (one per connected port)
  nvidia   none                                         ritter

Which bus actually answers (tested 2026-10-20): 128 byte EDID read at x50
after writing offset 0, raw /dev/i2c ioctls, compared with the connectors'
sysfs EDIDs; DDC/CI from ddcutil 6cae16c6e (detect valid display, getvcp 10).

Driver / connector  Bus via ddc       Bus via i2c-N     EDID at x50                 DDC/CI
------------------  ----------------  ----------------  --------------------------  --------------------
i915 DP (SST)       i2c-6 (same bus)  i2c-6             yes (P3421W direct on DP-1, yes, valid display
                                                        earlier 10-20)
i915 HDMI           i2c-2 GMBUS       --                yes (banner U3818DW)        yes
i915 DP MST         --                --                yes, on DPMST i2c-9 and     yes, both valid
                                                        i2c-10; each matches one
                                                        MST connector's EDID
amdgpu DP (SST)     i2c-3 "DM i2c     i2c-6 "DM aux     ddc bus: NO -- EIO, every   ddc bus: NO -- getvcp
                    hw bus 0"         hw bus 0"         try; subdir bus: yes        EIO; subdir bus: yes
amdgpu DP MST       --                --                yes, on DPMST i2c-7 (10-19) yes, valid display
                                                        and (10-20, two displays)   (10-20: both valid,
                                                        i2c-7 and i2c-8, each       then both failed:
                                                        matching one MST connector  hub can't handle two
                                                        -- then both EIO: hub       monitors on darksand)
                                                        limitation, see below
amdgpu DVI          i2c-5             --                yes (HP L2245w)             yes
amdgpu HDMI         i2c-4             --                (disconnected; EIO)         not tested
mgag200 VGA         i2c-0             --                no -- ENXIO; the sysfs EDID not tested
                                                        is empty too, so nothing
                                                        is answering at x50 there
nvidia DVI, DP      --                --                yes (10-21):                yes, valid,
                                                        i2c-19 adapter 4 (DVI-D-1,  "found by: EDID"
                                                        LP1965), i2c-21 adapter 7   (10-20)
                                                        (DP-2, LS34A650U), i2c-23
                                                        adapter 9 (DP-7, U2719DX);
                                                        each matches its
                                                        connector's sysfs EDID
nvidia DP MST       --                --                no adapter (10-19)          no

Answer for amdgpu DP: the EDID (and DDC/CI) is readable only on the bus
named by the i2c-N subdirectory -- the AUX bus, "AMDGPU DM aux hw bus 0".
The bus the ddc symlink points to, "AMDGPU DM i2c hw bus 0", fails every
EDID read with EIO and every DDC exchange with EIO.  So on amdgpu DP the ddc
link is the wrong bus for both EDID and DDC; on i915 the question does not
arise because ddc and i2c-N are the same bus.

Side observations from the same runs:
  - ddcutil detect on darksand lists the i2c-3 bus as an "Invalid display"
    for card2-DP-1 (HP ZR2740w, "found by: I2C bus number") in addition to
    the valid display on i2c-6.  The EDID it shows for i2c-3 must come from
    sysfs, since the bus itself cannot be read: a phantom of the real
    display.  Not investigated further.
  - banner's empty i915 AUX buses fail differently: i2c-6 and i2c-7 ENXIO,
    i2c-8 EREMOTEIO.  i2c-8 is DP-3's AUX; an AUX channel that reaches a
    device which then NAKs at x50 fits the hub being on DP-3, but this is
    suggestive only.
  - ritter: with the hub gone, the U2719DX is connected directly again but as
    card1-DP-7 on i2c-21.  On 10-19, before the hub, the DP display (model
    not recorded then, presumably the same U2719DX) was card1-DP-4 on
    i2c-22.  If so, on nvidia the connector name and bus can change on a
    replug; ddcutil matches by EDID either way.

darksand, 2026-10-20, hub back with two displays (attached 16:48 per the
kernel log, "DM_MST: DP12, 4-lane link detected"):
  - sysfs: card2-DP-1 (upstream) disconnected but keeps ddc->i2c-3, subdir
    i2c-6, drm_dp_aux0.  MST connectors DP-2..DP-5, drm_dp_aux1..4 "DPMST";
    DP-4 (NEC P241W) and DP-5 (HP ZR2740w) connected.  Two adapters, i2c-7
    and i2c-8, both "DPMST", both children of PCI 0000:06:00.0 -- the same
    picture as banner with two displays: one MST adapter per connected port.
  - First pass (~16:50): raw EDID read OK on i2c-7 (= DP-4, P241W) and i2c-8
    (= DP-5, ZR2740w).  ddcutil detect: three valid displays, i2c-7 and
    i2c-8 "found by: EDID".  i2c-6 (DP-1's AUX, the hub's upstream link) now
    fails with EREMOTEIO -- the same error banner's i2c-8 gave, which
    strengthens the guess that banner's hub was on DP-3.
  - Then the MST buses stopped answering, one after the other:
      getvcp 10 --bus 7    "No monitor detected on bus /dev/i2c-7" (x3)
      getvcp 10 --bus 8    OK, brightness 245
      a minute or so later: detect finds only i2c-5; raw EDID reads on
      i2c-7 and i2c-8 both EIO; --trcfunc i2c_check_bus shows
      i2c_get_parsed_edid_by_fd() returning EIO on bus 7.
    Meanwhile sysfs still showed DP-4 and DP-5 connected, dpms On, enabled,
    with their 128 byte EDIDs, and the adapters still present.  No kernel
    messages after 16:48.
  - Cause (per Sanford, 2026-10-20): the hub cannot handle two monitors on
    darksand, so this is a hub limitation, not a ddcutil or amdgpu sysfs
    finding.  No further two-display testing on darksand.  Note that the
    failure is invisible in sysfs: connectors stay "connected" with EDIDs
    and the DPMST adapters stay registered while every transfer returns EIO.

Name attributes
---------------
Three places carry a name: the i2c adapter (/sys/bus/i2c/devices/i2c-N/name,
the same file as ddc/name and i2c-N/name when those exist), and the
connector's drm_dp_auxN/name.

Driver / bus kind          i2c adapter name                     drm_dp_auxN/name
-------------------------  -----------------------------------  ---------------------------
i915 DP AUX (SST)          "AUX A/DDI A/PHY A"                  same as the adapter
                           "AUX USBC2/DDI TC2/PHY C" (ritter)
i915 GMBUS (HDMI)          "i915 gmbus dpa" .. "dpd",           (no aux)
                           "i915 gmbus tc1" .. "tc6"
amdgpu DP, ddc link        "AMDGPU DM i2c hw bus 0"             --
amdgpu DP, i2c-N subdir    "AMDGPU DM aux hw bus 0"             same as the subdir adapter
amdgpu HDMI/DVI            "AMDGPU DM i2c hw bus 1", "... 2"    (no aux)
amdgpu, no connector       "AMDGPU i2c bit bus OEM 0x97"        --
DP MST (i915 and amdgpu)   "DPMST"                              "DPMST"
mgag200 VGA                "Matrox DDC bus"                     (no aux)
nvidia                     "NVIDIA i2c adapter N at 1:00.0"     (none)
non-display adapters       "SMBus I801 adapter at 0000:00:1f.4",
                           "Synopsys DesignWare I2C adapter"

What the names tell, and do not:
  - "DPMST" comes from the DRM MST core, so it is the same on i915 and amdgpu.
    It marks both the MST adapter and every MST connector's drm_dp_aux, and
    is how ddcutil recognizes MST (i2c_bus_core.c:538/1050,
    ddc_phantom_displays.c:222, query_sysenv.c:485).  It does not tell
    which MST port the adapter belongs to: every MST connector's aux, and
    every MST adapter, carry the identical name.
  - On i915 SST DP the adapter name, ddc/name, i2c-N/name and
    drm_dp_auxN/name are all the same string.  On amdgpu DP drm_dp_auxN/name
    matches the i2c-N subdir ("aux hw bus 0") but not ddc/name ("i2c hw bus
    0") -- the name shows the two buses apart.
  - The i915 GMBUS and AUX names encode the hardware port (dpa..dpd, tc1..tc6,
    "DDI A", "TC2"), but that is not the connector name (HDMI-A-1, DP-1); the
    ddc link, not the name, ties them together.
  - nvidia names give only the adapter index and PCI address.

Examples:
  banner, 2026-10-18 (no hub)
           DP-1 ddc->i2c-6, subdir i2c-6, "AUX A/DDI A/PHY A";
           DP-2 -> i2c-7 "AUX C/DDI C/PHY C"; DP-3 -> i2c-8 "AUX D/DDI D/PHY D";
           HDMI-A-1..4 -> i2c-1..4 "i915 gmbus dpa".."dpd"
  banner, 2026-10-20 (hub attached, HP Z22i behind it)
           DP-1 to DP-3 unchanged (DP-1 Dell P3421W direct).  DP-3 was
             connected on 10-18 and is now disconnected, so the hub is
             presumably on DP-3 (inferred, not checked: needs debugfs/root);
             it keeps ddc->i2c-8 and its aux, like darksand's upstream port.
           New DP-4..DP-7 (MST): only drm_dp_aux3..6, name "DPMST";
             no ddc, no i2c-N subdir.  DP-5 is the connected one (HP Z22i,
             128 byte EDID).
           i2c-9 "DPMST", child of the PCI device 0000:03:00.0.
           ddcutil 6cae16c6e detect --verbose: i2c-9 -> card1-DP-5,
             "DRM_connector found by: EDID"; i2c-6 (DP-1) and i2c-2
             (HDMI-A-2) "found by: I2C bus number".
  banner, 2026-10-20 later (two displays on the hub: HP Z22i and the Dell
  P3421W, moved off DP-1)
           DP-1, DP-2, DP-3 all disconnected, each still with its ddc link,
             i2c-N subdir and drm_dp_aux0..2.  With DP-1 now empty too, the
             upstream port can no longer be picked out by status: the hub is
             on DP-1 or DP-3, and sysfs does not say which.
           DP-4..DP-7 unchanged in form (drm_dp_aux3..6 "DPMST" only); DP-5
             (HP Z22i, 128 byte EDID) and DP-6 (Dell P3421W, 256 byte EDID)
             connected.  DP-5 kept its connector number across the change.
           Two MST adapters now: i2c-9 and i2c-10, both "DPMST", both
             children of PCI device 0000:03:00.0, nothing else to tell them
             apart.  The new one took the next free bus number.
           ddcutil 6cae16c6e detect --verbose: i2c-9 -> card1-DP-5 (HP
             Z22i) and i2c-10 -> card1-DP-6 (Dell P3421W), both "found by:
             EDID"; i2c-2 (HDMI-A-2) "found by: I2C bus number".
  darksand, 2026-10-18 (no hub)
           card2-DP-1 ddc->i2c-3 "AMDGPU DM i2c hw bus 0", subdir i2c-6
           "AMDGPU DM aux hw bus 0"; DVI-D-1 -> i2c-5 "... hw bus 2";
           HDMI-A-1 -> i2c-4 "... hw bus 1"; card1-VGA-1 (mgag200) -> i2c-0
           "Matrox DDC bus"
  darksand, 2026-10-19 (hub on card2-DP-1)
           DP-1 keeps ddc->i2c-3, subdir i2c-6, drm_dp_aux0, but reports
             disconnected.
           DP-2..5 (MST): only drm_dp_aux1..4, "DPMST".  DP-3 connected.
           i2c-7 "DPMST", child of PCI device 0000:06:00.0.
           ddcutil 6cae16c6e: i2c-7 -> card2-DP-3, "found by: EDID";
             i2c-5 (DVI-D-1) "found by: I2C bus number".
  ritter, 2026-10-18 (no hub)
           i915 DP-1 ddc->i2c-16, subdir i2c-16, "AUX USBC2/DDI TC2/PHY C";
           HDMI-A-1/2 -> i2c-11/12 "i915 gmbus tc2"/"tc3"
           nvidia card1-*: no ddc, no subdir, no aux
  ritter, 2026-10-19 (hub on nvidia, Dell U2719DX behind it)
           New connector card1-DP-6, connected, 256 byte EDID, same attribute
           list as the other nvidia connectors.  Adapters still only i2c-17..23
           "NVIDIA i2c adapter N"; none answers for the U2719DX.  The only
           drm_dp_aux device (drm_dp_aux0) is the i915 DP-1's.

Points of note:
  1. amdgpu DP SST has two different buses: ddc gives the DM i2c hw bus, the
     i2c-N subdir gives the AUX bus.  On i915 the two agree.  Code assuming
     they always match gets one wrong on amdgpu.
  2. nvidia connector dirs contain only connector_id, device, dpms, edid,
     enabled, modes, power, status, subsystem, uevent.  Its adapters are
     children of PCI device 0000:01:00.0 and no connector links to them;
     connector-to-bus matching there needs an EDID comparison.
  3. The form of the ddc target tells where the adapter lives: bare "i2c-N"
     means a child of the connector (i915 DP AUX); "../../../i2c-N" means a
     child of the PCI device.
  4. DP MST behaves the same on i915 and amdgpu: the downstream connectors
     have only a drm_dp_aux* named "DPMST" -- nothing names the bus.  The
     MST adapter, also "DPMST", hangs off the PCI device.  There is one
     adapter per connected MST port, not per MST connector: with one display
     on the hub, darksand and banner each had one adapter for four MST
     connectors; with two displays banner had two (i2c-9, i2c-10).  Multiple
     MST adapters are indistinguishable in sysfs -- same name, same parent,
     no link to a connector -- so the connector-to-bus match needs an EDID
     comparison, which ddcutil does ("found by: EDID" for every MST display
     seen, including both on banner at once).  The hub's upstream
     connector keeps its ddc and AUX links but reports disconnected, so they
     do not lead to a display.
  5. nvidia MST is worse: the proprietary driver creates no i2c adapter and
     no drm_dp_aux device for a port behind the hub.  ddcutil detect does
     not list the display even as invalid, and --bus 20..23 each report "No
     monitor detected".  A display behind an MST hub on nvidia proprietary
     cannot be reached over /dev/i2c.

radeon not checked: only amdgpu and mgag200 are loaded on darksand.
*/


/** Attempts to extract an I2C bus number and additional information from a
 *  DRM card-connector directory. This is not always successful:
 *  - connector is on MST hub
 *  - Nvidia proprietary driver
 *
 *  @param dirname   <device>drm/cardN
 *  @param fn        connector name, e.g. card0-HDMI-1
 *  @param cbn       struct in which to collect results
 *
 *  @remark
 *  DP connectors:
 *  - normally have a i2c-N subdirectory
 *    - not present for MST
 *  - have drm_dp_aux subdirectory  (amdgpu, i915)
 *    - not present for Nvidia
 *  - name attribute in drm_dp_aux subdir may be "DPMST"
 *  - ddc/i2c-dev directory contains dir with name of "base" i2c-dev device
 *    - not present for MST
 *  HDMI, DVI connectors:
 *  - have ddc directory
 *    - ddc/i2c-dev contains subdirectory with i2c bus name
 *    - ddc/name exists
 */
void get_connector_bus_numbers(
      const char *            dirname,    // <device>/drm/cardN
      const char *            fn,         // card0-HDMI-1 etc
      Connector_Bus_Numbers * cbn)
{
   bool debug = false;
   int d = (IS_DBGTRC(debug, DDCA_TRC_NONE)) ? 1 : -1;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dirname=%s, fn=|%s|", dirname, fn);
   assert(dirname);
   assert(fn);
   int d0 = (debug) ? 1 : -1;
   bool validate_name = debug;

   bool is_dp_connector = (str_contains(fn, "-DP-") > 0) ;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "is_dp_connector=%s", sbool(is_dp_connector));

   cbn->i2c_busno = -1;      // 0 is valid bus number
   cbn->ddc_i2c_dev_i2c_busno = -1;
   cbn->connector_id = -1;

   int connector_id;
   bool found = RPT_ATTR_INT(d, &connector_id, dirname, fn, "connector_id");
   if (found)
      cbn->connector_id = connector_id;

   if (is_dp_connector) {  // DP  // was has_i2c_subdir
      // name attribute exists in multiple location
      char * aux_dir_name = NULL;
      char * i2cN_dir_name = NULL;
      char * ddc_dir_name = NULL;

      // Examine drm_dp_auxN subdirectory
      // Present: i915, amdgpu
      // Absent:  Nvidia
      char * drm_dp_aux_dir = NULL;
      bool has_drm_dp_aux_dir =    // does it exist? e.g. /sys/class/drm/card0-DP-1/drm_dp_aux0
            RPT_ATTR_SINGLE_SUBDIR(d0, &drm_dp_aux_dir, fn_starts_with, "drm_dp_aux", dirname, fn);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "has_drm_dp_aux_dir=%s, drm_dp_aux_dir = %s",
            SBOOL(has_drm_dp_aux_dir), drm_dp_aux_dir);
      if (has_drm_dp_aux_dir) {
         RPT_ATTR_TEXT(d0, &aux_dir_name, dirname, fn, drm_dp_aux_dir, "name");
         free(drm_dp_aux_dir);
      }

      // Examine i2c-N subdirectory
      // Present: i915, amdgpu (normal)
      // Absent:  amdgpu(MST), Nvidia
      char * i2cN_buf = NULL;   // i2c-N
      char * i2cN_buf2 = NULL;
      bool has_i2c_subdir =
               RPT_ATTR_SINGLE_SUBDIR(d0, &i2cN_buf, fn_starts_with,"i2c-", dirname, fn);
      if (has_i2c_subdir) {   // i2c-N directory not present for MST hub
         cbn->i2c_busno = i2c_name_to_busno(i2cN_buf);

         // e.g. /sys/class/drm/card0-DP-1/i2c-6/name:
         RPT_ATTR_TEXT(d0, &i2cN_dir_name, dirname, fn, i2cN_buf, "name");
      }

      // Examine ddc subdirectory.
      // Present: i915, amdgpu (normal)
      // Absent:  Nvidia, amdgpu(MST)
      bool has_ddc_subdir = RPT_ATTR_NOTE_SUBDIR(-1, NULL, dirname, fn, "ddc");
      // char * ddc_dir_path;
      if (has_ddc_subdir) {
         // RPT_ATTR_REALPATH(-1, &ddc_dir_path,  dirname, fn, "ddc");
         // RPT_ATTR_TEXT(-1, &ddc_dir_name, ddc_dir_path, "name");
         RPT_ATTR_TEXT(-1, &ddc_dir_name, dirname, fn, "ddc", "name");

         bool has_i2c_dev_subdir = RPT_ATTR_NOTE_SUBDIR(-1, NULL, dirname, fn, "ddc", "i2c-dev");
         if (has_i2c_dev_subdir) {
            // looking for e.g. /sys/bus/drm/card0-DP-1/ddc/i2c-dev/i2c-1
            has_i2c_subdir =
                  RPT_ATTR_SINGLE_SUBDIR(d0, &i2cN_buf2, fn_starts_with, "i2c-",
                                         dirname, fn, "ddc", "i2c-dev");
            if (has_i2c_subdir) {
               cbn->ddc_i2c_dev_i2c_busno = i2c_name_to_busno(i2cN_buf2);

               // RPT_ATTR_TEXT(d0, &cbn->base_dev, dirname, fn, "ddc", "i2c-dev", i2cN_buf2, "dev");

            }
         }
      }  //ddc subdirectory
      free(i2cN_buf);
      free(i2cN_buf2);

      // DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
      //      "connector: %s, aux_dir_name: |%s|, i2cN_dir_name: |%s|, ddc_dir_name: |%s|",
      //      fn, aux_dir_name, i2cN_dir_name, ddc_dir_name);
      if (aux_dir_name)
         cbn->name = strdup(aux_dir_name);
      else if (i2cN_dir_name)
         cbn->name = strdup(i2cN_dir_name);
      else if (ddc_dir_name)
         cbn->name = strdup(ddc_dir_name);
      else
         cbn->name = NULL;

      free(aux_dir_name);
      free(i2cN_dir_name);
      free(ddc_dir_name);
   } // DP

   else {   // not DP
      // Examine ddc subdirectory
      // Not present: Nvidia
      char * ddc_dir_path = NULL;
      bool found_ddc = RPT_ATTR_REALPATH(d0, &ddc_dir_path,    dirname, fn, "ddc");
      ASSERT_IFF(found_ddc, ddc_dir_path);  // guaranteed by RPT_ATTR_REALPATH()
      if (ddc_dir_path) {
         RPT_ATTR_TEXT(d0, &cbn->name, dirname, fn, "ddc", "name");
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "name=%s", cbn->name);
         // No ddc directory on Nvidia?
         // Examine ddc subdirectory

         char * i2cN_buf = NULL;
         // looking for e.g. /sys/bus/drm/card0-DVI-D-1/ddc/i2c-dev/i2c-1
         bool has_i2c_subdir =
             RPT_ATTR_SINGLE_SUBDIR(d0, &i2cN_buf, fn_starts_with, "i2c-",
                                             dirname, fn, "ddc", "i2c-dev");
         if (has_i2c_subdir) {
            cbn->i2c_busno = i2c_name_to_busno(i2cN_buf);
            // RPT_ATTR_TEXT(d0, &cur->base_dev, dirname, fn, "ddc", "i2c-dev", i2cN_buf, "dev");

            if (validate_name) {
               // Check that <connector>/ddc/i2c-dev/i2c-N/name and <connector>/ddc/name match
               char * ddc_i2c_dev_name = NULL;
               RPT_ATTR_TEXT(d0, &ddc_i2c_dev_name, dirname, fn, "ddc", "i2c-dev", i2cN_buf, "name");
               if (!streq(ddc_i2c_dev_name, cbn->name) && debug)
                     rpt_vstring(d0, "Unexpected: %s/ddc/i2c-dev/%s/name and %s/ddc/name do not match",
                                              fn, i2cN_buf, fn);
               free(ddc_i2c_dev_name);
            }
         }
         free(i2cN_buf);
         free(ddc_dir_path);
      }  // has ddc subdirectory

   }   // not DP

   if (IS_DBGTRC(debug, TRACE_GROUP))
      dbgrpt_connector_bus_numbers(cbn, 1);
    DBGTRC_DONE(debug, TRACE_GROUP, "");
}


//
// Debug Report
//

#ifdef UNUSED
// The sysfs basic connector report.  dbgrpt_sysfs_basic_connector_attributes() is
// referenced only by a commented out line in ddc_common_init.c.
static
void simple_report_one_connector0(
      const char * dirname,     // <device>/drm/cardN
      const char * simple_fn,   // card0-HDMI-1 etc
      bool         verbose,
      int          depth)
{
   bool debug = false;
   // verbose = true;
   int d1 = depth+1;
   DBGMSF(debug, "Starting. dirname=%s, simple_fn=%s", dirname, simple_fn);
   assert(dirname);
   assert(simple_fn);

   GByteArray * edid_byte_array = NULL;
   char * status       = NULL;
   char * connector_id = NULL;
   char * enabled      = NULL;
   POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_NAME(simple_fn);
   GET_ATTR_TEXT(&connector_id,    dirname, simple_fn, "connector_id");
   GET_ATTR_TEXT(&status,          dirname, simple_fn, "status");
   GET_ATTR_TEXT(&enabled,         dirname, simple_fn, "enabled");
   GET_ATTR_EDID(&edid_byte_array, dirname, simple_fn, "edid");
   Connector_Bus_Numbers * cbn = calloc(1, sizeof(Connector_Bus_Numbers));
   get_connector_bus_numbers(dirname, simple_fn, cbn);

   if (verbose || edid_byte_array || streq(status, "connected")) {
      rpt_nl();
      rpt_vstring(depth, "Connector: %s", simple_fn);
      rpt_vstring(d1,       "connector id: %s", connector_id);
      rpt_vstring(d1,       "status:       %s", status);
      rpt_vstring(d1,       "enabled:      %s", enabled);
      if (edid_byte_array) {
         Parsed_Edid * parsed = create_parsed_edid(edid_byte_array->data);
         if (parsed) {
            rpt_vstring(d1, "edid:         %s/%s/%s",   parsed->mfg_id, parsed->model_name, parsed->serial_ascii);
            free_parsed_edid(parsed);
         }
         else
            rpt_label(  d1, "edid:         parse failed");
      }
      rpt_vstring(d1,       "i2c busno:    %d", cbn->i2c_busno);
      rpt_vstring(d1,       "name:         %s", cbn->name);
   }
   free_connector_bus_numbers(cbn);
   free(status);
   free(connector_id);
   free(enabled);
   if (edid_byte_array)
      g_byte_array_free(edid_byte_array, true);

   DBGMSF(debug, "Done");
}


static
void simple_report_one_connector(
      const char * dirname,     // <device>/drm/cardN
      const char * simple_fn,   // card0-HDMI-1 etc
      void *       data,
      int          depth)
{
   simple_report_one_connector0(dirname, simple_fn, false, depth);
}


/** Reports sysfs attributes connector_id, enabled, status, dpms, and edid
 *  for each DRM connector.
 *
 *  @param depth  logical indentation depth
 */
void dbgrpt_sysfs_basic_connector_attributes(int depth) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "");
   int d0 = depth;
   rpt_nl();
   char * dname = "/sys/class/drm";

   rpt_vstring(d0, "*** Examining %s for card-connector dirs that appear to be connected ***", dname);
   dir_filtered_ordered_foreach(
                dname,
                is_card_connector_dir,        // filter function
                sys_drm_connector_name_cmp,   // ordering function
                simple_report_one_connector,
                NULL,                         // accumulator
                depth);
   DBGTRC_DONE(debug, TRACE_GROUP, "");
}
#endif


//
// Checks whether connector_id exists
//

#ifdef UNUSED
// all_sys_drm_connectors_have_connector_id_direct() and its called functions.
// called only from #ifdefed out section of ddc_common_init.3

typedef struct {
   bool   all_connectors_have_connector_id;
} Check_Connector_Id_Present_Accumulator;

static
bool check_connector_id_present(
      const char *  dirname,
      const char *  fn,
      void *        accumulator,
      int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dirname=|%s|, fn=|%s|", dirname, fn);
   int debug_depth = (debug) ? 1 : -1;

   bool terminate = false;
   int this_connector_id = -1;
   Check_Connector_Id_Present_Accumulator * accum = accumulator;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "accum->all_connectors_have_connector_id=%s",
         SBOOL(accum->all_connectors_have_connector_id));

   bool resolves = true;
#ifdef ISSUE_641
   // See the ISSUE_641 comment block in sysfs_base.c.  Taking an entry that does
   // not resolve for a connector lacking connector_id would answer false for the
   // system and terminate the walk, so real connectors after it are not seen.
   resolves = RPT_ATTR_NOTE_SUBDIR(debug_depth, NULL, dirname, fn);
#endif
   if (resolves) {
      bool found = RPT_ATTR_INT(debug_depth, &this_connector_id, dirname, fn, "connector_id");
      if (!found) {
         accum->all_connectors_have_connector_id = false;
         terminate = true;
      }
   }

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, terminate, "accum->all_connectors_have_connector_id = %s",
         SBOOL(accum->all_connectors_have_connector_id));
   return terminate;
}


/** Checks if attribute connector_id exists for all sysfs drm connectors
 *
 *  @return true if all drm connectors have connector_id, false if not
 *
 *  /remark
 *  returns true if there are no drm_connectors
 */
bool all_sys_drm_connectors_have_connector_id_direct() {
   bool debug = false;
   int depth = 0;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "depth=%d", depth);

   Check_Connector_Id_Present_Accumulator accum;
   accum.all_connectors_have_connector_id = true;
   dir_foreach_terminatable(
         "/sys/class/drm",
         predicate_cardN_connector,       // filter function
         check_connector_id_present,
         &accum,
         depth);

   DBGTRC_RET_BOOL(debug, DDCA_TRC_I2C, accum.all_connectors_have_connector_id, "");
   return accum.all_connectors_have_connector_id;
}
#endif


//
// Connector id functions
//
// Get DRM connector name given an I2C bus number or connector id.
//

#ifdef UNUSED
typedef struct {
   int    connector_id;
   // char * connector_id_s;
   char * connector_name;
} Check_Connector_Id_Accumulator;


static
bool check_connector_id(
      const char *  dirname,
      const char *  fn,
      void *        accumulator,
      int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dirname=|%s|, fn=|%s|", dirname, fn);
   int debug_depth = (debug) ? 1 : -1;

   bool terminate = false;
   int this_connector_id = -1;
   Check_Connector_Id_Accumulator * accum = accumulator;
   // DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "accum->connector_id=%d, accum->connector_id_s=|%s|",
   //       accum->connector_id, accum->connector_id_s);
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "accum->connector_id=%d", accum->connector_id);

   bool resolves = true;
#ifdef ISSUE_641
   // See the ISSUE_641 comment block in sysfs_base.c.  Such an entry cannot
   // match, its connector_id being unreadable, so this only saves the attempt.
   resolves = RPT_ATTR_NOTE_SUBDIR(debug_depth, NULL, dirname, fn);
#endif
   if (resolves) {
      bool connector_id_found =
            RPT_ATTR_INT(debug_depth, &this_connector_id, dirname, fn, "connector_id");
      if (connector_id_found && this_connector_id == accum->connector_id) {
         accum->connector_name = strdup(fn);
         terminate = true;
      }
   }

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, terminate, "accum->connector_name = |%s|", accum->connector_name);
   return terminate;
}


/** Given a DRM connector id, return the sysfs connector name
 *
 *  @param  connector_id
 *  @return connector name, e.g. card1-DP-1, caller must free
 */
char * get_sys_drm_connector_name_by_connector_id(int connector_id) {
   bool debug = false;
   int depth = 0;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "connector_id=%d", connector_id);

   char connector_id_s[20];
   snprintf(connector_id_s, 20, "%d", connector_id);

   Check_Connector_Id_Accumulator accum;
   accum.connector_id = connector_id;
   // accum.connector_id_s = connector_id_s;
   accum.connector_name = NULL;

   dir_foreach_terminatable(
         "/sys/class/drm",
         predicate_cardN_connector,       // filter function
         check_connector_id,
         &accum,
         depth);

   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %s", accum.connector_name);
   return accum.connector_name;
}
#endif


#ifdef UNUSED
typedef struct {
   int    busno;
   char * connector_name;
} Check_Busno_Accumulator;


static
bool check_busno(
      const char *  dirname,
      const char *  fn,
      void *        accumulator,
      int           depth)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dirname=|%s|, fn=|%s|", dirname, fn);

   bool terminate = false;
   Check_Busno_Accumulator * accum = accumulator;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "accum->busno=%d", accum->busno);

   bool resolves = true;
#ifdef ISSUE_641
   // See the ISSUE_641 comment block in sysfs_base.c.  Such an entry cannot
   // match, get_connector_bus_numbers() leaving cbn->i2c_busno at -1, so this
   // only saves the work.
   resolves = RPT_ATTR_NOTE_SUBDIR((debug) ? 1 : -1, NULL, dirname, fn);
#endif
   if (resolves) {
      Connector_Bus_Numbers * cbn = calloc(1, sizeof(Connector_Bus_Numbers));
      get_connector_bus_numbers(dirname, fn, cbn);

      if (cbn->i2c_busno == accum->busno) {
         terminate = true;
         accum->connector_name = g_strdup(fn);
      }
      free_connector_bus_numbers(cbn);
   }

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, terminate, "accum->connector_name = |%s|", accum->connector_name);
   return terminate;
}


/** Given a I2C bus number, return the name of the connector for that
 *  bus number.
 *
 *  @param  busno  i2c bus number
 *  @return connector name
 */
char * get_sys_drm_connector_name_by_busno(int busno) {
   bool debug = false;
   int depth = 0;
   DBGTRC_STARTING(debug, DDCA_TRC_I2C, "busno=%d", busno);

   Check_Busno_Accumulator accum;
   accum.busno = busno;
   accum.connector_name = NULL;

   dir_foreach_terminatable(
         "/sys/class/drm",
         predicate_cardN_connector,       // filter function
         check_busno,
         &accum,
         depth);

   DBGTRC_DONE(debug, DDCA_TRC_I2C, "Returning: %s", accum.connector_name);
   return accum.connector_name;
}
#endif


// The following functions are not really generic sysfs utilities, and more
// properly belong in a file in subdirectory base, but to avoid yet more file
// proliferation are included here.


/** Given the sysfs path to an adapter of some sort, returns
 *  the name of its driver.
 *
 *  @param adapter_path
 *  @param depth        logical indentation depth
 *  @return name of driver module, NULL if not found
 *
 *  Parameter **depth** behaves as usual for sysfs RPT_... functions.
 *  If depth >= 0, sysfs attributes are reported.
 *  If depth <  0, there is no output
 *
 *  Caller is responsible for freeing the returned value
 */
char * get_driver_for_adapter(char * adapter_path, int depth) {
   char * basename = NULL;
   RPT_ATTR_REALPATH_BASENAME(depth, &basename, adapter_path, "driver", "module");
   return basename;
}


/** Given a sysfs node, walk up the chain of device directory links
 *  until an adapter node is found.
 *
 *  @param  path   e.g. /sys/bus/i2c/devices/i2c-5
 *  @param  resolvable pointer to boolean set false  if unresolvable
 *  @param  depth  logical indentation depth
 *  @return sysfs path to adapter, NULL if not found
 *
 *  if resolution succeeds, &resolvable is unchanged
 *
 *  Caller is responsible for freeing the returned value
 */
#ifdef ISSUE_641
char * sysfs_find_adapter(char * path, bool* resolvable ) {
#else
char * sysfs_find_adapter(char * path) {
#endif
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "path=%s", path);
   assert(path);
   int depth = (IS_DBGTRC(debug, DDCA_TRC_NONE)) ? 2 : -1;

   char * devpath = NULL;
   // Resolve before the walk rather than relying on the ".." steps within it to
   // do so.  The /sys/devices test in the loop condition is evaluated before the
   // first iteration, and callers pass paths under /sys/bus/i2c/devices (
   // get_basic_i2c_info(), get_i2c_driver_info(), get_driver_for_busno()) or
   // under /sys/class/drm, none of which would pass it.
   char * rp1 = realpath(path, NULL);
#ifdef ISSUE_641
   if (!*rp1) {
      *resolvable = false;
      goto bye;
   }
#endif
   char * rp2 = NULL;

   // rp1 is NULL if realpath() above failed, e.g. the path does not exist, and
   // the rp1 term in the loop condition then ends the walk before it starts.
   // "" and "/" need no separate tests: neither has the /sys/devices prefix.

   // The walk stays within /sys/devices.  A device class attribute lives on the
   // device node or on one of its ancestors there, so nothing above /sys/devices
   // can answer the question - and worse, a probe for "class" outside it finds
   // /sys/class, the sysfs class DIRECTORY rather than an attribute.  That probe
   // looks like a success: glibc fopen() on a directory succeeds, getline()
   // returns -1, and file_get_first_line() returns its allocated empty buffer
   // regardless, so RPT_ATTR_TEXT() reports true and /sys is taken to be the
   // adapter.
   //
   // A device with no class attribute anywhere in its chain therefore yields a
   // NULL adapter path, which callers already handle.  Platform i2c controllers
   // are the usual case - the DisplayLink evdi adapter, the i2c controllers of
   // ARM boards - and get_i2c_device_sysfs_class() reports 0 for them.  Whether
   // that means the bus cannot serve a monitor is decided later.

   while(!devpath && rp1 && g_str_has_prefix(rp1, "/sys/devices"))
   {
      if ( RPT_ATTR_TEXT(depth, NULL, rp1, "class")) {
          devpath = rp1;
      }
      else {
         // A failed realpath() leaves rp2 NULL, so rp1 becomes NULL and the rp1
         // term in the loop condition ends the walk.  No separate test needed.
#ifdef ISSUE_641
         if (!RPT_ATTR_REALPATH(depth, &rp2, rp1, "..")) {
            *resolvable = false;
            devpath = NULL;
            free(rp1);
            goto bye;
         }
#else
         RPT_ATTR_REALPATH(depth, &rp2, rp1, "..");
#endif
         free(rp1);
         rp1 = rp2;
         rp2 = NULL;
      }
   }
   if (!devpath)
      free(rp1);

#ifdef ISSUE_641
bye:
#endif
   DBGTRC_DONE(debug,TRACE_GROUP, "Returning: %s", devpath);
   return devpath;
}


/** Given a sysfs node, walk up the chain of device directory links
 *  until an adapter node is found, and return the name of its driver.
 *
 *  @param  path   e.g. /sys/bus/i2c/drivers/i2c-5
 *  @param  depth  logical indentation depth
 *  @return driver name, NULL if not found
 *
 *  Parameter **depth** behaves as usual for sysfs RPT_... functions.
 *  If depth >= 0, sysfs attributes are reported.
 *  If depth <  0, there is no output
 *
 *  Caller is responsible for freeing the returned value
 */
char *
find_adapter_and_get_driver(char * path, int depth) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "path=%s,  depth=%d", path, depth);
   assert(path);
   assert(strlen(path)>0);

   char * result = NULL;
   char * adapter_path = sysfs_find_adapter(path);
   if (adapter_path) {
      result = get_driver_for_adapter(adapter_path, depth);
      free(adapter_path);
   }

   DBGTRC_DONE(debug, DDCA_TRC_NONE,"Returning: %s", result);
   return result;
}


/** Given a sysfs node, walk up the chain of device directories until one
 *  that is bound to a driver is found, and return the name of that driver.
 *
 *  @param  path   e.g. /sys/bus/i2c/devices/i2c-5
 *  @param  depth  logical indentation depth
 *  @return driver name, NULL if not found
 *
 *  Unlike find_adapter_and_get_driver(), which stops at the first ancestor
 *  having a PCI class attribute, this stops at the first ancestor having a
 *  driver link.  The two differ when the device bound to a driver is not the
 *  PCI device:
 *  - The Intel LPSS DesignWare i2c controllers are platform children
 *    (i2c_designware.N) of a PCI function bound to intel_lpss_pci.  The class
 *    walk reports intel_lpss_pci.
 *  - A device whose driver is not on a PCI device at all, e.g. a DisplayLink
 *    evdi card, has no class attribute in its chain if it sits under
 *    /sys/devices/platform, so the class walk reports nothing; if it sits
 *    under a USB device, the class walk reaches the USB host controller and
 *    reports xhci_hcd.
 *
 *  The name returned is the basename of the driver link, not of
 *  driver/module.  A built-in driver, e.g. i2c_designware, has no module link.
 *
 *  Parameter **depth** behaves as usual for sysfs RPT_... functions.
 *  If depth >= 0, sysfs attributes are reported.
 *  If depth <  0, there is no output
 *
 *  Caller is responsible for freeing the returned value
 */
char *
find_bound_driver(const char * path, int depth) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "path=%s,  depth=%d", path, depth);
   assert(path);

   char * result = NULL;
   // As in sysfs_find_adapter(), resolve first, and stay within /sys/devices.
   // A failed realpath() leaves rp1 NULL, which ends the walk.
   char * rp1 = realpath(path, NULL);
   char * rp2 = NULL;
   while (!result && rp1 && g_str_has_prefix(rp1, "/sys/devices")) {
      if (!RPT_ATTR_REALPATH_BASENAME(depth, &result, rp1, "driver")) {
         RPT_ATTR_REALPATH(depth, &rp2, rp1, "..");
         free(rp1);
         rp1 = rp2;
         rp2 = NULL;
      }
   }
   free(rp1);

   DBGTRC_DONE(debug, TRACE_GROUP, "Returning: %s", result);
   return result;
}


#ifdef OLD
char * sysfs_find_adapter_old(char * path) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "path=%s", path);
   assert(path);
   int depth = (debug) ? 2 : -1;

   char * devpath = NULL;
// #ifdef OUT
   if ( RPT_ATTR_NOTE_SUBDIR(depth, NULL, path, "device") ) {
       if ( RPT_ATTR_TEXT(depth, NULL, path, "device", "class") ) {
          RPT_ATTR_REALPATH(depth, &devpath, path, "device");
       }
       else {
          char p2[PATH_MAX];
           g_snprintf(p2, PATH_MAX, "%s/device", path);
           devpath = sysfs_find_adapter(p2);
       }
   }
   else
// #endif
   {
      char * rp1 = NULL;
      char * rp2 = NULL;
      RPT_ATTR_REALPATH(depth, &rp1, path);
      if ( RPT_ATTR_TEXT(depth, NULL, rp1, "class")) {
          devpath = rp1;
      }
      else {
         RPT_ATTR_REALPATH(depth, &rp2, rp1, "..");
         free(rp1);
         DBGF(debug, "   rp2 = %s", rp2);
         if ( RPT_ATTR_TEXT(depth, NULL, rp2, "../class"))
            devpath = rp2;
         else
            free(rp2);
      }
   }

   DBGTRC_DONE(debug,TRACE_GROUP, "Returning: %s", devpath);
   return devpath;
}
#endif


/** Returns the name of the video driver for an I2C bus.
 *
 * @param  busno   I2C bus number
 * @return driver name, NULL if can't determine
 *
 * Caller is responsible for freeing the returned string.
 */
char * get_driver_for_busno(int busno) {
   char path[PATH_MAX];
   g_snprintf(path, PATH_MAX, "/sys/bus/i2c/devices/i2c-%d", busno);
   char * result = find_bound_driver(path, -1);
   return result;
}


#ifdef DUPLICATIVE
/** Gets the driver name of an I2C device,
 *  i.e. the basename of /sys/bus/i2c/devices/i2c-n/device/driver/module
 *
 *  \param  busno   I2C bus number
 *  \return newly allocated string containing driver name
 *          NULL if not found
 *
 *  \remark
 *  Caller is responsible for freeing returned value
 */
char *
get_i2c_sysfs_driver_by_busno(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "busno=%d", busno);
   int depth = (debug) ? 2 : -1;

   char * driver_name = NULL;
   char workbuf[100];
#ifdef FAILS_FOR_NVIDIA
   snprintf(workbuf, 100, "/sys/bus/i2c/devices/i2c-%d/device/driver/module", busno);
   DBGF(debug, "workbuf(1) = %s", workbuf);
   driver_name = get_rpath_basename(workbuf);
   if (!driver_name) {
      snprintf(workbuf, 100, "/sys/bus/i2c/devices/i2c-%d/device/device/device/driver/module", busno);
      DBGF(debug, "workbuf(2) = %s", workbuf);
      driver_name = get_rpath_basename(workbuf);
   }
#endif
   snprintf(workbuf, 100, "/sys/bus/i2c/devices/i2c-%d", busno);
   DBGF(debug, "workbuf(3) = %s", workbuf);
   char * adapter_path  = sysfs_find_adapter(workbuf);
   if (adapter_path) {
      // RPT_ATTR_TEXT(             depth, &result->adapter_class,  adapter_path, "class");
      RPT_ATTR_REALPATH_BASENAME(depth, &driver_name,         adapter_path, "driver");
      // RPT_ATTR_TEXT(             depth, &result->driver_version, adapter_path, "driver/module/version");
      free(adapter_path);
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "busno=%d, Returning %s", busno, driver_name);
   return driver_name;
}


/** Gets the name of the driver for a /dev/i2c-N device,
 *  i.e. the basename of /sys/bus/i2c/devices/i2c-n/device/driver/module
 *
 *  \param  device_name   e.g. /dev/i2c-n
 *  \return newly allocated string containing driver name
 *          NULL if not found
 *
 *  \remark
 *  Caller is responsible for freeing returned value
 */
char *
get_i2c_sysfs_driver_by_device_name(char * device_name) {
   bool debug = false;
   if (debug)
      printf("(%s) Starting. device_name = %s", __func__, device_name);
   char * driver_name = NULL;
   int busno = extract_number_after_hyphen(device_name);
   if (busno >= 0) {
      driver_name = get_i2c_sysfs_driver_by_busno(busno);
   }
   if (debug)
      printf("(%s) Done. Returning: %s", __func__, driver_name);
   return driver_name;
}
#endif


#ifdef UNUSED
/** Gets the name of the driver for a /dev/i2c-N device, specified by its file descriptor.
 *  i.e. the basename of /sys/bus/i2c/devices/i2c-n/device/driver/module
 *
 *  \param  fd   file descriptor
 *  \return newly allocated string containing driver name
 *          NULL if not found
 *
 *  \remark
 *  Caller is responsible for freeing returned value
 */
char *
get_i2c_sysfs_driver_by_fd(int fd) {
   bool debug = false;
   char * driver_name = NULL;
   int busno = extract_number_after_hyphen(filename_for_fd_t(fd));
   if (busno >= 0) {
      driver_name = get_i2c_sysfs_driver_by_busno(busno);
   }
   if (debug)
      printf("(%s) fd=%d, returning %s\n", __func__, fd, driver_name);
   return driver_name;
}
#endif


/** Gets the sysfs name of an I2C device,
 *  i.e. the value of /sys/bus/i2c/devices/i2c-n/name
 *
 *  \param  busno   I2C bus number
 *  \return newly allocated string containing attribute value,
 *          NULL if not found
 *
 *  \remark
 *  Caller is responsible for freeing returned value
 */
char *
get_i2c_device_sysfs_name(int busno)
{
   char workbuf[50];
   snprintf(workbuf, 50, "/sys/bus/i2c/devices/i2c-%d/name", busno);
   char * name = file_get_first_line(workbuf, /*verbose */ false);
   // DBGMSG("busno=%d, returning: %s", busno, bool_repr(result));
   return name;
}


/** Gets the class of an I2C device,
 *  i.e. /sys/bus/i2c/devices/i2c-n/device/class
 *  or   /sys/bus/i2c/devices/i2c-n/device/device/device/class
 *
 *  \param  busno   I2C bus number
 *  \return device class
 *          0 if not found (invalid bus number)
 */
uint32_t
get_i2c_device_sysfs_class(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "busno=%d", busno);

   uint32_t result = 0;
   int pathno = 0;
   char* device_path[3];
   device_path[0] =  g_strdup_printf("/sys/bus/i2c/devices/i2c-%d", busno);
   device_path[1] =  g_strdup_printf("/sys/bus/i2c/devices/i2c-%d/device", busno);
   device_path[2] =  g_strdup_printf("/sys/bus/i2c/devices/i2c-%d/i2c-dev/i2c-%d/device", busno, busno);
   
   for (pathno = 0; pathno < 3; pathno++) {
      char * rpath = realpath(device_path[pathno], NULL);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "device_path=%s, rpath=%s", device_path[pathno], rpath);
      if (rpath) {
#ifdef ISSUE_641
         char * adapter_path = sysfs_find_adapter(rpath, loc_resolvable);
#else
         char * adapter_path = sysfs_find_adapter(rpath);
#endif
         // DBGF(debug, "adapter_path=%s", adapter_path);
         if (adapter_path)  {
            char * s_class = read_sysfs_attr(adapter_path, "class", /*verbose*/ true);
            if (s_class) {
               // DBGF(debug, "Found %s/class", adapter_path);
               str_to_int(s_class, (int*) &result, 16);   // if fails, &result unchanged
               free(s_class);
            }
            free(adapter_path);
         }
         free(rpath);
      }
      if (result)    // so pathno  is valid
         break;
   }


   free(device_path[0]);
   free(device_path[1]);
   free(device_path[2]);

   DBGTRC_DONE(debug, TRACE_GROUP, "busno=%d, device_path=%d, Returning 0x%08x", busno, pathno, result);
   return result;
}


// Was called only by sysfs_is_ignorable_i2c_device(), from the class == 0 test that
// no longer exempts SoC systems.
/** Checks if this is a System On A Chip (SOC) system.
 *
 * @return true/false
 *
 *  @remark
 *  This is a cheap function, but if it turns out to be widely used
 *  the result can be cached.
 */
bool sysfs_is_soc_system() {
   bool debug = false;

   bool result = false;
   int depth = (debug) ? 1 : -1;
   result = RPT_ATTR_SINGLE_SUBDIR(depth, NULL, str_starts_with, "soc", "/sys/devices","platform");

   DBGMSF(debug, "is_soc_system() returning %s", sbool(result));
   return result;
}


static bool
ignorable_i2c_device_sysfs_name(const char * name, const char * driver) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "name=|%s|, driver=|%s|", name, driver);

   bool result = false;
   const char * ignorable_prefixes[] = {
         "SMBus",
         "Synopsys DesignWare",
         "soc:i2cdsi",   // Raspberry Pi
         "smu",          // Mac G5, probing causes system hang
         "mac-io",       // Mac G5
         "u4",           // Mac G5
         "AMDGPU SMU",   // AMD Navi2 variants, e.g. RX 6000 series
         "AMDGPU DM i2c OEM bus",
         NULL };
   if (name) {
      if (starts_with_any(name, ignorable_prefixes) >= 0)
         result = true;
      else if (streq(driver, "nouveau")) {
         if ( !str_starts_with(name, "nvkm-") ) {
            result = true;
         }
      }
   }

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE, result, "name=|%s|, driver=|%s|", name, driver);
   return result;
}


/** Checks if an I2C bus cannot be a DDC/CI connected monitor
 *  and therefore can be ignored, e.g. if it is an SMBus device.
 *
 *  \param  busno  I2C bus number
 *  \return true if ignorable, false if not
 *
 *  \remark
 *  returns true if invalid bus number
 */
bool
sysfs_is_ignorable_i2c_device(int busno) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "busno=%d", busno);

   // It is possible for a display device to have an I2C bus
   // that should be ignored.  Recent AMD Navi board (e.g. RX 6000)
   // have an I2C SMU bus that will hang the card if probed.
   // So first check for specific device names to ignore.
   // If not found, then base the result on the device's class.

   bool ignorable = false;
   char * name = get_i2c_device_sysfs_name(busno);
   // char * driver = get_i2c_sysfs_driver_by_busno(busno);
   char * driver = get_driver_for_busno(busno);
   if (!streq(name,"DPMST")) {      // streq() handles NULL
      if (name) {
         ignorable = ignorable_i2c_device_sysfs_name(name, driver);
         // DBGF(debug, "   busno=%d, name=|%s|, ignorable_i2c_sysfs_name() returned %s",
         //                 busno, name, sbool(ignorable));
      }

      if (!ignorable) {
         uint32_t class = get_i2c_device_sysfs_class(busno);
         DBGF(debug, "get_i2c_device_sysfs_class(%d) returned 0x%08x ", busno, class);
         if (class == 0) {
            /* No class attribute was found anywhere above this i2c device.
             *
             * The attribute is a PCI class code, so class == 0 means only that
             * the adapter has no PCI ancestor.  That is true of every platform
             * i2c controller, video or not -- DisplayLink/evdi, and the i2c
             * controllers of ARM boards.  It was never evidence that the bus
             * cannot serve a monitor, and rejecting on it lost real display
             * buses: see pull request #619, "Do not ignore sysfs class being
             * zero".  The SoC exemption that addressed #619 tested for a
             * /sys/devices/platform/soc* node, which many ARM platforms do not
             * have (their controllers appear as e.g. ff3c0000.i2c), so those
             * systems kept losing buses.  Hence no rejection on class alone.
             *
             * With no name either, there is no evidence of any kind: a real
             * adapter always has a name attribute, so this is a bus that does
             * not exist or cannot be read.  Nothing to gain by probing it.
             *
             * What this leaves: for a class-less bus the name test above is the
             * only filter.  It already covers every hang documented to date --
             * smu, mac-io and u4 (Mac G5, platform devices, hence class-less
             * and previously caught here as well), AMDGPU SMU, SMBus, Synopsys
             * DesignWare.  Note also that the adapter class rejection in
             * i2c_check_bus() is guarded on the class being non-NULL, so it
             * does not apply to these buses either.  A bus that hangs when
             * probed must therefore be added to ignorable_prefixes above.
             */
            if (!name)
               ignorable = true;
         }
         else {
            DBGF(debug, "   class = 0x%08x", class);
            uint32_t cl2 = class & 0xffff0000;
            DBGF(debug, "   cl2 = 0x%08x", cl2);
            ignorable = (cl2 != 0x030000 &&
                         cl2 != 0x0a0000);    // docking station
         }
      }
   }
   free(name);    // safe if NULL
   free(driver);  // ditto

   DBGTRC_RET_BOOL(debug, DDCA_TRC_NONE,ignorable, "busno=%d", busno);
   return ignorable;
}


//
// Functions that tell the Nvidia driver to refresh attributes
// Can only be executed by root, so might only use useful in
// a future service running as root.
//

bool enable_write_detect_to_status = false;



//
// Possibly write "detect" to attribute status before reading connector attributes
// with nvidia driver
//

void possibly_write_detect_to_status(const char * driver, const char * connector) {
   bool debug = false;
   assert(driver);
   assert(connector);
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "driver=%s, connector=%s", driver, connector);
   bool wrote_detect_to_status = false;

   bool do_driver = streq(driver, "nvidia");
   if (enable_write_detect_to_status && do_driver && connector) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Writing detect to status");
      char path[50];
      g_snprintf(path, 50, "/sys/class/drm/%s/status", connector);
      FILE * f = fopen(path, "w");
      if (f) {
         fputs("detect", f);
         fclose(f);
         wrote_detect_to_status = true;
      }
      else {
         DBGTRC(debug, DDCA_TRC_NONE, "fopen() failed. connector=%s,  errno=%d", connector, errno);
      }
   }

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "wrote detect to status: %s",
               SBOOL(wrote_detect_to_status));
}


void possibly_write_detect_to_status_by_connector_path(const char * connector_path) {
   bool debug = false;
    int d = (debug) ? 1 : -1;
    if (enable_write_detect_to_status) {
       char * driver = find_bound_driver(connector_path, d);
       if (driver) {
          char * connector = g_path_get_basename(connector_path);   // e.g. card0-DP-1
          possibly_write_detect_to_status(driver, connector);
          g_free(connector);
          free(driver);
       }
    }
}


void possibly_write_detect_to_status_by_connector_name(const char * connector) {
   bool debug = false;
   int d = (debug) ? 1 : -1;
   if (enable_write_detect_to_status) {
      char path[50];
      g_snprintf(path, 50, "/sys/class/drm/%s", connector);
      char * driver = find_bound_driver(path, d);
      if (driver) {
         possibly_write_detect_to_status(driver, connector);
        free(driver);
      }
   }
}


void possibly_write_detect_to_status_by_businfo(I2C_Bus_Info * businfo) {
   if (enable_write_detect_to_status) {
      if (!businfo->driver)
         businfo->driver = get_driver_for_busno(businfo->busno);
      possibly_write_detect_to_status(businfo->driver, businfo->drm_connector_name);
   }
}


void possibly_write_detect_to_status_by_dref(Display_Ref * dref) {
   if (enable_write_detect_to_status) {
      if (dref->io_path.io_mode == DDCA_IO_I2C && !dref->disconnected) {
         I2C_Bus_Info * businfo = dref->detail;
         possibly_write_detect_to_status_by_businfo(businfo);
      }
      else {
         if (dref->drm_connector) {
            POSSIBLY_WRITE_DETECT_TO_STATUS_BY_CONNECTOR_NAME(dref->drm_connector);
         }
      }
   }
}


void init_sysfs_simple() {
   RTTI_ADD_FUNC(find_adapter_and_get_driver);
   RTTI_ADD_FUNC(find_bound_driver);
   RTTI_ADD_FUNC(get_connector_bus_numbers);
   RTTI_ADD_FUNC(get_i2c_device_sysfs_class);
   RTTI_ADD_FUNC(ignorable_i2c_device_sysfs_name);
   RTTI_ADD_FUNC(possibly_write_detect_to_status);
   RTTI_ADD_FUNC(sysfs_find_adapter);
   RTTI_ADD_FUNC(sysfs_is_ignorable_i2c_device);
}
