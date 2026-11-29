plugin_name = screensaver-proxy

plugin_LTLIBRARIES = libscreensaver-proxy.la

libscreensaver_proxy_la_SOURCES =	\
	gsd-screensaver-proxy-manager.c	\
	gsd-screensaver-proxy-manager.h	\
	gsd-screensaver-proxy-plugin.c

libscreensaver_proxy_la_CPPFLAGS =				\
	-I$(top_srcdir)/gnome-settings-daemon			\
	-DGNOME_SETTINGS_LOCALEDIR=\""$(datadir)/locale"\"	\
	$(AM_CPPFLAGS)

libscreensaver_proxy_la_CFLAGS =	\
	$(PLUGIN_CFLAGS)		\
	$(SETTINGS_PLUGIN_CFLAGS)	\
	$(AM_CFLAGS)

libscreensaver_proxy_la_LDFLAGS = $(GSD_PLUGIN_LDFLAGS)

libscreensaver_proxy_la_LIBADD  = \
	$(top_builddir)/gnome-settings-daemon/libgsd.la	\
	$(top_builddir)/gnome-settings-daemon/libunity-settings-daemon.la	\
	$(SETTINGS_PLUGIN_LIBS)	\
	$(NULL)

libexec_PROGRAMS = usd-test-screensaver-proxy

usd_test_screensaver_proxy_SOURCES =		\
	test-screensaver-proxy.c			\
	gsd-screensaver-proxy-manager.c		\
	gsd-screensaver-proxy-manager.h

usd_test_screensaver_proxy_CPPFLAGS =					\
	-I$(top_srcdir)/data/					\
	-I$(top_srcdir)/gnome-settings-daemon			\
	-I$(top_srcdir)/plugins/common				\
	-DGNOME_SETTINGS_LOCALEDIR=\""$(datadir)/locale"\"	\
	-DLIBEXECDIR=\""$(libexecdir)"\"			\
	$(AM_CPPFLAGS)

usd_test_screensaver_proxy_CFLAGS =			\
	$(PLUGIN_CFLAGS)		\
	$(SETTINGS_PLUGIN_CFLAGS)	\
	$(AM_CFLAGS)

usd_test_screensaver_proxy_LDADD =						\
	$(top_builddir)/gnome-settings-daemon/libgsd.la		\
	$(top_builddir)/gnome-settings-daemon/libunity-settings-daemon.la    \
	$(top_builddir)/plugins/common/libcommon.la		\
	$(SETTINGS_DAEMON_LIBS)			\
	$(SETTINGS_PLUGIN_LIBS)

check_PROGRAMS = test-screensaver-proxy-dbus

test_screensaver_proxy_dbus_SOURCES =		\
	test-screensaver-proxy-dbus.c		\
	gsd-screensaver-proxy-manager.h

test_screensaver_proxy_dbus_CPPFLAGS = $(usd_test_screensaver_proxy_CPPFLAGS)
test_screensaver_proxy_dbus_CFLAGS = $(usd_test_screensaver_proxy_CFLAGS)
test_screensaver_proxy_dbus_LDADD =					\
	$(top_builddir)/gnome-settings-daemon/libgsd.la		\
	$(top_builddir)/gnome-settings-daemon/libunity-settings-daemon.la	\
	$(SETTINGS_PLUGIN_LIBS)

AM_TESTS_ENVIRONMENT = \
	GSETTINGS_BACKEND=memory; export GSETTINGS_BACKEND; \
	G_DEBUG=gc-friendly; export G_DEBUG;

TESTS = $(check_PROGRAMS)

plugin_in_files = screensaver-proxy.gnome-settings-plugin.in

plugin_DATA = $(plugin_in_files:.gnome-settings-plugin.in=.gnome-settings-plugin)

EXTRA_DIST = $(plugin_in_files)

CLEANFILES = $(plugin_DATA)

DISTCLEANFILES = $(plugin_DATA)

@GSD_INTLTOOL_PLUGIN_RULE@
