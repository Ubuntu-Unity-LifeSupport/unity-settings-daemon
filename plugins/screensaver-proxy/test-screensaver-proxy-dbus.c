/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of the screensaver proxy's D-Bus side: org.freedesktop.ScreenSaver
 * as its clients see it, across start(), stop() and finalize. The manager's
 * source is included so that its state can be checked.
 *
 * Each case runs in its own process on its own private session bus: the
 * manager and the session connection are singletons of the process. Client
 * calls are asynchronous with a bounded wait, because the proxy's objects
 * are served from this same thread.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "config.h"

#include "gsd-screensaver-proxy-manager.c"

#define SS_NAME   GSD_SCREENSAVER_PROXY_DBUS_SERVICE
#define SS_PATH   GSD_SCREENSAVER_PROXY_DBUS_PATH
#define SS_IFACE  GSD_SCREENSAVER_PROXY_DBUS_INTERFACE

#define WAIT_MS 5000

static GTestDBus *bus;

static gboolean
timeout_cb (gpointer data)
{
        *(gboolean *) data = TRUE;
        return G_SOURCE_REMOVE;
}

/* iterate until *flag or the bounded wait is over */
static gboolean
wait_for (gboolean *flag, guint ms)
{
        gboolean timed_out = FALSE;
        guint id = g_timeout_add (ms, timeout_cb, &timed_out);

        while (!*flag && !timed_out)
                g_main_context_iteration (NULL, TRUE);
        if (!timed_out)
                g_source_remove (id);
        return *flag;
}

static void
spin (guint ms)
{
        gboolean never = FALSE;

        wait_for (&never, ms);
}

typedef struct {
        gboolean  done;
        GVariant *reply;
        GError   *error;
} Call;

static void
call_done (GObject *source, GAsyncResult *res, gpointer data)
{
        Call *call = data;

        call->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &call->error);
        call->done = TRUE;
}

/* a method call that must be answered within the bounded wait */
static void
call (GDBusConnection *connection, const char *name, const char *path, const char *iface,
      const char *method, GVariant *args, const char *reply_type, Call *c)
{
        c->done = FALSE;
        c->reply = NULL;
        c->error = NULL;
        g_dbus_connection_call (connection, name, path, iface, method, args,
                                reply_type ? G_VARIANT_TYPE (reply_type) : NULL,
                                G_DBUS_CALL_FLAGS_NO_AUTO_START, WAIT_MS, NULL, call_done, c);
        g_assert_true (wait_for (&c->done, WAIT_MS + 1000));
}

/* a client on its own connection, with its own unique name */
static GDBusConnection *
client_new (void)
{
        GDBusConnection *connection;
        GError *error = NULL;

        connection = g_dbus_connection_new_for_address_sync (g_test_dbus_get_bus_address (bus),
                                                             G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                             G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                             NULL, NULL, &error);
        g_assert_no_error (error);
        return connection;
}

static gboolean
name_has_owner (GDBusConnection *client, const char *name)
{
        Call c;
        gboolean owned = FALSE;

        call (client, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
              "NameHasOwner", g_variant_new ("(s)", name), "(b)", &c);
        g_assert_no_error (c.error);
        g_variant_get (c.reply, "(b)", &owned);
        g_variant_unref (c.reply);
        return owned;
}

static gboolean
wait_for_owner (GDBusConnection *client, const char *name, gboolean owned)
{
        gint64 end = g_get_monotonic_time () + WAIT_MS * 1000;

        while (g_get_monotonic_time () < end) {
                if (name_has_owner (client, name) == owned)
                        return TRUE;
                spin (50);
        }
        return FALSE;
}

/* whether the object at path of the unique name has the interface; an
 * object that is not there does not */
static gboolean
has_interface (GDBusConnection *client, const char *unique_name, const char *path, const char *iface)
{
        GDBusNodeInfo *node;
        const char *xml;
        gboolean found;
        Call c;

        call (client, unique_name, path, "org.freedesktop.DBus.Introspectable", "Introspect",
              NULL, "(s)", &c);
        if (c.error != NULL) {
                g_assert_true (g_error_matches (c.error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD) ||
                               g_error_matches (c.error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_OBJECT));
                g_clear_error (&c.error);
                return FALSE;
        }
        g_variant_get (c.reply, "(&s)", &xml);
        node = g_dbus_node_info_new_for_xml (xml, NULL);
        g_assert_nonnull (node);
        found = g_dbus_node_info_lookup_interface (node, iface) != NULL;
        g_dbus_node_info_unref (node);
        g_variant_unref (c.reply);
        return found;
}

/* Inhibit with no org.gnome.SessionManager on the bus: the client gets an
 * error and the proxy keeps no cookie for it. GLib's criticals are not
 * fatal here, so that the outcome is checked, not the first critical. */
static void
test_inhibit_without_session_manager (void)
{
        GDBusConnection *client = client_new ();
        GsdScreensaverProxyManager *manager;
        Call c;

        g_log_set_always_fatal (G_LOG_FATAL_MASK);

        manager = gsd_screensaver_proxy_manager_new ();
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));

        call (client, SS_NAME, SS_PATH, SS_IFACE, "Inhibit",
              g_variant_new ("(ss)", "test", "test"), "(u)", &c);
        g_assert_null (c.reply);
        g_assert_nonnull (c.error);
        g_clear_error (&c.error);
        g_assert_cmpuint (g_hash_table_size (manager->priv->cookie_ht), ==, 0);

        g_object_unref (client);
}

/* after finalize the objects are no longer registered on the session
 * connection, which outlives the manager */
static void
test_unregistered_after_finalize (void)
{
        GDBusConnection *client = client_new ();
        GsdScreensaverProxyManager *manager;
        GDBusConnection *connection;
        char *unique_name;

        manager = gsd_screensaver_proxy_manager_new ();
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));
        connection = g_object_ref (manager->priv->connection);
        unique_name = g_strdup (g_dbus_connection_get_unique_name (connection));
        g_assert_true (has_interface (client, unique_name, SS_PATH, SS_IFACE));

        gsd_screensaver_proxy_manager_stop (manager);
        g_object_unref (manager);
        spin (100);
        g_assert_false (has_interface (client, unique_name, SS_PATH, SS_IFACE));
        g_assert_false (has_interface (client, unique_name, GSD_SCREENSAVER_PROXY_DBUS_PATH2, SS_IFACE));

        g_free (unique_name);
        g_object_unref (connection);
        g_object_unref (client);
}

/* stop() and start() again before the session bus was delivered: the
 * name is still taken once it is */
static void
test_owned_after_early_stop (void)
{
        GDBusConnection *client = client_new ();
        GsdScreensaverProxyManager *manager;

        manager = gsd_screensaver_proxy_manager_new ();
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        gsd_screensaver_proxy_manager_stop (manager);
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));

        g_object_unref (client);
}

/* stop() releases org.freedesktop.ScreenSaver, start() takes it again */
static void
test_name_released_on_stop (void)
{
        GDBusConnection *client = client_new ();
        GsdScreensaverProxyManager *manager;

        manager = gsd_screensaver_proxy_manager_new ();
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));

        gsd_screensaver_proxy_manager_stop (manager);
        spin (200);
        g_assert_false (name_has_owner (client, SS_NAME));

        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));

        g_object_unref (client);
}

/* A stand-in for org.gnome.SessionManager. It runs in its own thread, with
 * its own main context and connection, so that the proxy's synchronous
 * calls from this thread are answered. */

#define FAKE_COOKIE 4242

static const gchar fake_session_xml[] =
"<node>"
"  <interface name='org.gnome.SessionManager'>"
"    <method name='Inhibit'>"
"      <arg type='s' name='app_id' direction='in'/>"
"      <arg type='u' name='toplevel_xid' direction='in'/>"
"      <arg type='s' name='reason' direction='in'/>"
"      <arg type='u' name='flags' direction='in'/>"
"      <arg type='u' name='inhibit_cookie' direction='out'/>"
"    </method>"
"    <method name='Uninhibit'>"
"      <arg type='u' name='inhibit_cookie' direction='in'/>"
"    </method>"
"  </interface>"
"</node>";

typedef struct {
        GMainContext *context;
        GMainLoop    *loop;
        gboolean      ready;
        gint          uninhibits;
        guint         last_uninhibit;
        gboolean      uninhibited;
} FakeSession;

static void
fake_session_method_call (GDBusConnection       *connection,
                          const gchar           *sender,
                          const gchar           *object_path,
                          const gchar           *interface_name,
                          const gchar           *method_name,
                          GVariant              *parameters,
                          GDBusMethodInvocation *invocation,
                          gpointer               user_data)
{
        FakeSession *fake = user_data;

        if (g_strcmp0 (method_name, "Inhibit") == 0) {
                g_dbus_method_invocation_return_value (invocation, g_variant_new ("(u)", FAKE_COOKIE));
        } else if (g_strcmp0 (method_name, "Uninhibit") == 0) {
                guint cookie;

                g_variant_get (parameters, "(u)", &cookie);
                g_atomic_int_set ((gint *) &fake->last_uninhibit, cookie);
                g_atomic_int_inc (&fake->uninhibits);
                g_dbus_method_invocation_return_value (invocation, NULL);
                g_atomic_int_set (&fake->uninhibited, TRUE);
                g_main_context_wakeup (g_main_context_default ());
        }
}

static const GDBusInterfaceVTable fake_session_vtable = {
        fake_session_method_call, NULL, NULL
};

static gpointer
fake_session_thread (gpointer data)
{
        FakeSession *fake = data;
        GDBusConnection *connection;
        GDBusNodeInfo *info;
        GError *error = NULL;
        GVariant *reply;

        g_main_context_push_thread_default (fake->context);
        connection = g_dbus_connection_new_for_address_sync (g_test_dbus_get_bus_address (bus),
                                                             G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                             G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                             NULL, NULL, &error);
        g_assert_no_error (error);
        info = g_dbus_node_info_new_for_xml (fake_session_xml, &error);
        g_assert_no_error (error);
        g_dbus_connection_register_object (connection, "/org/gnome/SessionManager", info->interfaces[0],
                                           &fake_session_vtable, fake, NULL, &error);
        g_assert_no_error (error);
        reply = g_dbus_connection_call_sync (connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                             "org.freedesktop.DBus", "RequestName",
                                             g_variant_new ("(su)", "org.gnome.SessionManager", 0),
                                             G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, &error);
        g_assert_no_error (error);
        g_variant_unref (reply);
        g_atomic_int_set (&fake->ready, TRUE);
        g_main_context_wakeup (g_main_context_default ());

        g_main_loop_run (fake->loop);
        return NULL;
}

static FakeSession *
fake_session_start (void)
{
        FakeSession *fake = g_new0 (FakeSession, 1);

        fake->context = g_main_context_new ();
        fake->loop = g_main_loop_new (fake->context, FALSE);
        g_thread_unref (g_thread_new ("fake-session", fake_session_thread, fake));
        g_assert_true (wait_for (&fake->ready, WAIT_MS));
        return fake;
}

/* stop() ends the idle inhibitors the proxy took for its clients */
static void
test_uninhibit_on_stop (void)
{
        GDBusConnection *client = client_new ();
        GsdScreensaverProxyManager *manager;
        FakeSession *fake;
        guint cookie = 0;
        Call c;

        fake = fake_session_start ();
        g_assert_true (wait_for_owner (client, "org.gnome.SessionManager", TRUE));

        manager = gsd_screensaver_proxy_manager_new ();
        g_assert_true (gsd_screensaver_proxy_manager_start (manager, NULL));
        g_assert_true (wait_for_owner (client, SS_NAME, TRUE));

        call (client, SS_NAME, SS_PATH, SS_IFACE, "Inhibit",
              g_variant_new ("(ss)", "test", "test"), "(u)", &c);
        g_assert_no_error (c.error);
        g_variant_get (c.reply, "(u)", &cookie);
        g_variant_unref (c.reply);
        g_assert_cmpuint (cookie, ==, FAKE_COOKIE);

        gsd_screensaver_proxy_manager_stop (manager);
        g_assert_true (wait_for (&fake->uninhibited, WAIT_MS));
        spin (200);
        g_assert_cmpint (g_atomic_int_get (&fake->uninhibits), ==, 1);
        g_assert_cmpuint (g_atomic_int_get ((gint *) &fake->last_uninhibit), ==, FAKE_COOKIE);

        g_object_unref (client);
}

typedef struct {
        const char *path;
        void      (*func) (void);
} Case;

static const Case cases[] = {
        { "/screensaver-proxy/inhibit-without-session-manager", test_inhibit_without_session_manager },
        { "/screensaver-proxy/unregistered-after-finalize", test_unregistered_after_finalize },
        { "/screensaver-proxy/owned-after-early-stop", test_owned_after_early_stop },
        { "/screensaver-proxy/name-released-on-stop", test_name_released_on_stop },
        { "/screensaver-proxy/uninhibit-on-stop", test_uninhibit_on_stop },
};

static void
run_case (gconstpointer data)
{
        const Case *c = data;

        if (g_test_subprocess ()) {
                bus = g_test_dbus_new (G_TEST_DBUS_NONE);
                g_test_dbus_up (bus);
                c->func ();
                /* the session connection lives as long as the process */
                g_test_dbus_stop (bus);
                return;
        }

        g_test_trap_subprocess (NULL, 60 * G_USEC_PER_SEC,
                                G_TEST_SUBPROCESS_INHERIT_STDOUT | G_TEST_SUBPROCESS_INHERIT_STDERR);
        if (!g_test_trap_has_passed ())
                g_test_fail ();
}

int
main (int argc, char **argv)
{
        guint i;
        char **args;
        int n_args;

        /* report every case, not only up to the first failing one */
        args = g_new0 (char *, argc + 2);
        for (n_args = 0; n_args < argc; n_args++)
                args[n_args] = argv[n_args];
        args[n_args++] = (char *) "--keep-going";
        g_test_init (&n_args, &args, NULL);

        for (i = 0; i < G_N_ELEMENTS (cases); i++)
                g_test_add_data_func (cases[i].path, &cases[i], run_case);

        return g_test_run ();
}
