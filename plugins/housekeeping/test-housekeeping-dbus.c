/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of the housekeeping manager's D-Bus registration. The manager's
 * source is included so that its state can be checked; start() is not
 * used, it needs the plugin's settings.
 *
 * Each case runs in its own process on its own private session bus: the
 * manager and the session connection are singletons of the process.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "config.h"

#include "gsd-housekeeping-manager.c"

#define HOUSEKEEPING_IFACE "org.gnome.SettingsDaemon.Housekeeping"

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

/* iterate until the manager has the session connection, or the bounded
 * wait is over */
static void
wait_for_connection (GsdHousekeepingManager *manager)
{
        gint64 end = g_get_monotonic_time () + WAIT_MS * 1000;

        while (manager->priv->connection == NULL && g_get_monotonic_time () < end)
                spin (50);
}

/* a stop() before the session bus was delivered (the plugin switched off
 * and on at session start): the object is still registered once it is.
 * The registration request is made from _new(), and its result needs a
 * turn of the main loop. Warnings are not fatal here, so that the outcome
 * is checked. */
static void
test_registered_after_early_stop (void)
{
        GDBusConnection *client = client_new ();
        GsdHousekeepingManager *manager;
        GDBusConnection *connection;

        g_log_set_always_fatal (G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);

        manager = gsd_housekeeping_manager_new ();
        gsd_housekeeping_manager_stop (manager);
        wait_for_connection (manager);

        connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
        g_assert_nonnull (connection);
        g_assert_true (has_interface (client, g_dbus_connection_get_unique_name (connection),
                                      GSD_HOUSEKEEPING_DBUS_PATH, HOUSEKEEPING_IFACE));

        g_object_unref (connection);
        g_object_unref (client);
}

/* after finalize the object is no longer registered on the session
 * connection, which outlives the manager */
static void
test_unregistered_after_finalize (void)
{
        GDBusConnection *client = client_new ();
        GsdHousekeepingManager *manager;
        GDBusConnection *connection;
        const char *unique_name;

        manager = gsd_housekeeping_manager_new ();
        wait_for_connection (manager);
        g_assert_nonnull (manager->priv->connection);
        connection = g_object_ref (manager->priv->connection);
        unique_name = g_dbus_connection_get_unique_name (connection);
        g_assert_true (has_interface (client, unique_name, GSD_HOUSEKEEPING_DBUS_PATH, HOUSEKEEPING_IFACE));

        gsd_housekeeping_manager_stop (manager);
        g_object_unref (manager);
        spin (100);
        g_assert_false (has_interface (client, unique_name, GSD_HOUSEKEEPING_DBUS_PATH, HOUSEKEEPING_IFACE));

        g_object_unref (connection);
        g_object_unref (client);
}

typedef struct {
        const char *path;
        void      (*func) (void);
} Case;

static const Case cases[] = {
        { "/housekeeping/registered-after-early-stop", test_registered_after_early_stop },
        { "/housekeeping/unregistered-after-finalize", test_unregistered_after_finalize },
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
