/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of the power manager's stop() and of its battery warning levels. The
 * manager's source is included so that its state can be set and checked;
 * start() is not used, it needs RandR, XTEST, UPower and the plugin's
 * settings.
 *
 * Runs under xvfb-run (debian/rules): stop() reaches the core idle monitor.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "config.h"

#include "gsd-power-manager.c"

/* stop() disconnects the manager from the logind proxy, which a call in
 * flight can keep alive after stop() */
static void
test_stop_disconnects_logind (void)
{
        GTestDBus *bus = g_test_dbus_new (G_TEST_DBUS_NONE);
        GDBusConnection *connection;
        GsdPowerManager *manager;
        GDBusProxy *proxy;
        GError *error = NULL;

        g_test_dbus_up (bus);
        connection = g_dbus_connection_new_for_address_sync (g_test_dbus_get_bus_address (bus),
                                                             G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                             G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                             NULL, NULL, &error);
        g_assert_no_error (error);

        manager = g_object_new (GSD_TYPE_POWER_MANAGER, NULL);
        proxy = g_dbus_proxy_new_sync (connection,
                                       G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                                       G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
                                       NULL,
                                       SYSTEMD_DBUS_NAME,
                                       SYSTEMD_DBUS_PATH,
                                       SYSTEMD_DBUS_INTERFACE,
                                       NULL,
                                       &error);
        g_assert_no_error (error);
        /* as start() connects it */
        manager->priv->logind_proxy = g_object_ref (proxy);
        g_signal_connect (manager->priv->logind_proxy, "g-signal",
                          G_CALLBACK (logind_proxy_signal_cb),
                          manager);

        /* the manager was never started: no UPower client */
        g_test_expect_message ("GLib-GObject", G_LOG_LEVEL_CRITICAL, "*invalid (NULL) pointer instance*");
        g_test_expect_message ("GLib-GObject", G_LOG_LEVEL_CRITICAL, "*G_TYPE_CHECK_INSTANCE*");
        gsd_power_manager_stop (manager);
        g_test_assert_expected_messages ();

        g_assert_null (manager->priv->logind_proxy);
        g_assert_cmpuint (g_signal_handler_find (proxy, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, manager), ==, 0);

        g_object_unref (proxy);
        g_object_unref (manager);
        g_dbus_connection_close_sync (connection, NULL, NULL);
        g_object_unref (connection);
        g_test_dbus_down (bus);
        g_object_unref (bus);
}

/* a wireless mouse or keyboard: low below 26 %, critical below 13 % */
static void
test_warning_mouse_keyboard (void)
{
        const UpDeviceKind kinds[] = { UP_DEVICE_KIND_MOUSE, UP_DEVICE_KIND_KEYBOARD };
        const struct { gdouble percentage; GsdPowerManagerWarning warning; } levels[] = {
                { 30.0, WARNING_NONE },
                { 26.0, WARNING_NONE },
                { 25.9, WARNING_LOW },
                { 13.0, WARNING_LOW },
                { 12.9, WARNING_CRITICAL },
                {  5.0, WARNING_CRITICAL },
        };
        GsdPowerManager *manager = g_object_new (GSD_TYPE_POWER_MANAGER, NULL);
        UpDevice *device = up_device_new ();
        guint k, l;

        for (k = 0; k < G_N_ELEMENTS (kinds); k++) {
                for (l = 0; l < G_N_ELEMENTS (levels); l++) {
                        g_object_set (device,
                                      "kind", kinds[k],
                                      "state", UP_DEVICE_STATE_UNKNOWN,
                                      "percentage", levels[l].percentage,
                                      NULL);
                        g_assert_cmpint (engine_get_warning (manager, device), ==, levels[l].warning);
                }

                /* no level to warn about: only that it discharges */
                g_object_set (device, "state", UP_DEVICE_STATE_DISCHARGING, "percentage", 30.0, NULL);
                g_assert_cmpint (engine_get_warning (manager, device), ==, WARNING_DISCHARGING);
                /* no warning while it charges */
                g_object_set (device, "state", UP_DEVICE_STATE_CHARGING, "percentage", 5.0, NULL);
                g_assert_cmpint (engine_get_warning (manager, device), ==, WARNING_NONE);
        }

        g_object_unref (device);
        g_object_unref (manager);
}

int
main (int argc, char **argv)
{
        gtk_test_init (&argc, &argv, NULL);

        g_test_add_func ("/power/stop-disconnects-logind", test_stop_disconnects_logind);
        g_test_add_func ("/power/warning-mouse-keyboard", test_warning_mouse_keyboard);

        return g_test_run ();
}
