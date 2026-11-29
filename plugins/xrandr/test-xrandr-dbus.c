/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of the xrandr manager's D-Bus registration across stop(). The
 * manager's source is included so that the registration can be made
 * without start(), which needs the plugin's settings and UPower.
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

#include "gsd-xrandr-manager.c"

#define XRANDR_IFACE "org.gnome.SettingsDaemon.XRANDR_2"

#define WAIT_MS 5000

static GTestDBus *bus;

static gboolean
wait_timeout_cb (gpointer data)
{
        *(gboolean *) data = TRUE;
        return G_SOURCE_REMOVE;
}

/* iterate until *flag or the bounded wait is over */
static gboolean
wait_for (gboolean *flag, guint ms)
{
        gboolean timed_out = FALSE;
        guint id = g_timeout_add (ms, wait_timeout_cb, &timed_out);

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
wait_for_owner (GDBusConnection *client, const char *name)
{
        gint64 end = g_get_monotonic_time () + WAIT_MS * 1000;

        while (g_get_monotonic_time () < end) {
                if (name_has_owner (client, name))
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

/* the registration start() makes; returns the session connection */
static GDBusConnection *
register_and_wait (GsdXrandrManager *manager, GDBusConnection *client)
{
        manager->priv->running = TRUE;
        register_manager_dbus (manager);
        g_assert_true (wait_for_owner (client, GSD_XRANDR_DBUS_NAME));
        return g_object_ref (manager->priv->connection);
}

/* stop(): the object goes with the name */
static void
test_unregistered_on_stop (void)
{
        GDBusConnection *client = client_new ();
        GsdXrandrManager *manager = gsd_xrandr_manager_new ();
        GDBusConnection *connection;
        const char *unique_name;

        connection = register_and_wait (manager, client);
        unique_name = g_dbus_connection_get_unique_name (connection);
        g_assert_true (has_interface (client, unique_name, GSD_XRANDR_DBUS_PATH, XRANDR_IFACE));

        gsd_xrandr_manager_stop (manager);
        spin (100);
        g_assert_false (has_interface (client, unique_name, GSD_XRANDR_DBUS_PATH, XRANDR_IFACE));

        g_object_unref (connection);
        g_object_unref (client);
}

/* after a stop(), a start() and a stop() again before the session bus was
 * delivered: nothing is released twice, and the late bus result is
 * dropped quietly (warnings are fatal here) */
static void
test_early_stop_after_restart (void)
{
        GDBusConnection *client = client_new ();
        GsdXrandrManager *manager = gsd_xrandr_manager_new ();
        GDBusConnection *connection;

        connection = register_and_wait (manager, client);
        gsd_xrandr_manager_stop (manager);

        manager->priv->running = TRUE;
        register_manager_dbus (manager);
        gsd_xrandr_manager_stop (manager);
        spin (200);
        g_assert_null (manager->priv->connection);

        g_object_unref (connection);
        g_object_unref (client);
}

typedef struct {
        const char *path;
        void      (*func) (void);
} Case;

static const Case cases[] = {
        { "/xrandr/unregistered-on-stop", test_unregistered_on_stop },
        { "/xrandr/early-stop-after-restart", test_early_stop_after_restart },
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
