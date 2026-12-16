# File src/unit_tests/ddc/Makefile.am
# Unit tests for modules in src/ddc.

# serial-tests: use the simple test runner (run each TEST, check exit status)
# rather than the parallel-tests harness, which requires config/test-driver.
AUTOMAKE_OPTIONS = serial-tests

AM_CPPFLAGS =    \
-I$(srcdir)      \
-I$(top_srcdir)/src/public \
-I$(top_srcdir)/src

AM_CFLAGS = -Wall -fPIC


# Unlike the other src/unit_tests/* directories, ddc/*.c files
# cross-reference each other and the rest of the ddcutil core (i2c,
# dynvcp, sysfs, vcp, base, util, and conditionally usb/dw) extensively,
# so there is no small per-directory library to link against. Instead,
# link the top-level libcommon convenience library -- the same aggregate
# the ddcutil executable itself links -- plus the same external libraries
# ddcutil_LDADD/libcommon_la_LIBADD pull in (see top-level src/Makefile.am).
LIBCOMMON = $(top_builddir)/src/libcommon.la

EXTRA_SYSLIBS = $(ACL_LIBS) $(JANSSON_LIBS) $(UDEV_LIBS) $(LIBUSB_LIBS)
if USE_X11_COND
EXTRA_SYSLIBS += $(LIBX11_LIBS) $(XEXT_LIBS) $(XRANDR_LIBS)
endif
if USE_DBUS_COND
EXTRA_SYSLIBS += $(DBUS_LIBS)
endif
if USE_SYSTEMD_COND
EXTRA_SYSLIBS += $(SYSTEMD_LIBS)
endif
if USE_LIBDRM_COND
EXTRA_SYSLIBS += $(LIBDRM_LIBS)
endif

check_PROGRAMS = ../../unit_test_executables/ddc/test_ddc_try_data ../../unit_test_executables/ddc/test_ddc_vcp_version \
  ../../unit_test_executables/ddc/test_ddc_phantom_displays ../../unit_test_executables/ddc/test_ddc_display_selection \
  ../../unit_test_executables/ddc/test_ddc_serialize ../../unit_test_executables/ddc/test_ddc_dumpload \
  ../../unit_test_executables/ddc/test_ddc_open_close ../../unit_test_executables/ddc/test_ddc_displays
TESTS = ../../unit_test_executables/ddc/test_ddc_try_data ../../unit_test_executables/ddc/test_ddc_vcp_version \
  ../../unit_test_executables/ddc/test_ddc_phantom_displays ../../unit_test_executables/ddc/test_ddc_display_selection \
  ../../unit_test_executables/ddc/test_ddc_serialize ../../unit_test_executables/ddc/test_ddc_dumpload \
  ../../unit_test_executables/ddc/test_ddc_open_close ../../unit_test_executables/ddc/test_ddc_displays

______unit_test_executables_ddc_test_ddc_displays_SOURCES  = test_ddc_displays.c
______unit_test_executables_ddc_test_ddc_displays_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_displays_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_open_close_SOURCES  = test_ddc_open_close.c
______unit_test_executables_ddc_test_ddc_open_close_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_open_close_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_try_data_SOURCES  = test_ddc_try_data.c
______unit_test_executables_ddc_test_ddc_try_data_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_try_data_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_vcp_version_SOURCES  = test_ddc_vcp_version.c
______unit_test_executables_ddc_test_ddc_vcp_version_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_vcp_version_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

# --wrap does not work with link time optimization: the linker plugin sees no
# reference to __wrap_get_i2c_device_sysfs_name() and GCC discards it before
# the call is redirected (OBS Debian builds use -flto=auto -ffat-lto-objects).
# Both compilation and linking must use -fno-lto: _CFLAGS disables LTO during
# compilation, and the custom _LINK rule passes -Wc,-fno-lto to override any
# LTO flags during linking. This ensures the object file is non-LTO and links
# correctly with ld.bfd which lacks the LTO plugin.
______unit_test_executables_ddc_test_ddc_phantom_displays_LDFLAGS = -Wl,--wrap=get_i2c_device_sysfs_name
______unit_test_executables_ddc_test_ddc_phantom_displays_LINK = \
	$(LIBTOOL) $(AM_V_lt) --tag=CC $(AM_LIBTOOLFLAGS) \
	$(LIBTOOLFLAGS) --mode=link $(CCLD) $(AM_CFLAGS) $(CFLAGS) \
	$(______unit_test_executables_ddc_test_ddc_phantom_displays_LDFLAGS) \
	$(LDFLAGS) -Wc,-fno-lto -o $@
______unit_test_executables_ddc_test_ddc_phantom_displays_SOURCES  = test_ddc_phantom_displays.c
______unit_test_executables_ddc_test_ddc_phantom_displays_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_phantom_displays_CFLAGS   = $(AM_CFLAGS) -fno-lto
______unit_test_executables_ddc_test_ddc_phantom_displays_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_display_selection_SOURCES  = test_ddc_display_selection.c
______unit_test_executables_ddc_test_ddc_display_selection_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_display_selection_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_serialize_SOURCES  = test_ddc_serialize.c
______unit_test_executables_ddc_test_ddc_serialize_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS) $(JANSSON_CFLAGS)
______unit_test_executables_ddc_test_ddc_serialize_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm

______unit_test_executables_ddc_test_ddc_dumpload_SOURCES  = test_ddc_dumpload.c
______unit_test_executables_ddc_test_ddc_dumpload_CPPFLAGS = $(AM_CPPFLAGS) $(GLIB_CFLAGS)
______unit_test_executables_ddc_test_ddc_dumpload_LDADD    = $(LIBCOMMON) $(GLIB_LIBS) $(EXTRA_SYSLIBS) -lm
