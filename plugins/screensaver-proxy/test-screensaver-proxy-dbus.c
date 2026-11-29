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

typedef struct {
        const char *path;
        void      (*func) (void);
} Case;

static const Case cases[] = {
        { "/screensaver-proxy/inhibit-without-session-manager", test_inhibit_without_session_manager },
        { "/screensaver-proxy/unregistered-after-finalize", test_unregistered_after_finalize },
        { "/screensaver-proxy/owned-after-early-stop", test_owned_after_early_stop },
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
