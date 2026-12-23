/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of a stream whose active port is not in its port list, as PipeWire
 * reports for a Bluetooth headset while its profile changes. The control's
 * source is included so that UI devices can be put into its tables; no
 * sound server is used.
 *
 * Each case runs in its own process: a failure used to abort the process.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "config.h"

#include "gvc-mixer-control.c"

static GList *
one_port (const char *name)
{
        GvcMixerStreamPort *port = g_slice_new0 (GvcMixerStreamPort);

        port->port = g_strdup (name);
        port->human_port = g_strdup (name);
        port->available = TRUE;
        return g_list_prepend (NULL, port);
}

/* a stream with the one port "a" */
static GvcMixerStream *
stream_new (gboolean is_source)
{
        pa_channel_map pa_map;
        GvcChannelMap *map;
        GvcMixerStream *stream;

        pa_channel_map_init_stereo (&pa_map);
        map = gvc_channel_map_new_from_pa_channel_map (&pa_map);

        stream = is_source ? gvc_mixer_source_new (NULL, 7, map)
                           : gvc_mixer_sink_new (NULL, 7, map);
        gvc_mixer_stream_set_ports (stream, one_port ("a"));
        g_object_unref (map);
        return stream;
}

/* a UI device of the stream, for the port (or without one), in the table */
static GvcMixerUIDevice *
add_device (GvcMixerControl *control, GvcMixerStream *stream, const char *port)
{
        gboolean is_source = GVC_IS_MIXER_SOURCE (stream);
        GvcMixerUIDevice *device;

        device = g_object_new (GVC_TYPE_MIXER_UI_DEVICE,
                               "type", (guint) (is_source ? UIDeviceInput : UIDeviceOutput),
                               "port-name", port,
                               "description", "Headset",
                               "origin", "Card",
                               "stream-id", (gint) gvc_mixer_stream_get_id (stream),
                               NULL);
        g_hash_table_insert (is_source ? control->priv->ui_inputs : control->priv->ui_outputs,
                             GUINT_TO_POINTER (gvc_mixer_ui_device_get_id (device)),
                             device);
        return device;
}

static void
test_port_missing (void)
{
        GvcMixerStream *stream = stream_new (FALSE);

        /* no active port yet */
        g_assert_null (gvc_mixer_stream_get_port (stream));

        gvc_mixer_stream_set_port (stream, "a");
        g_assert_cmpstr (gvc_mixer_stream_get_port (stream)->port, ==, "a");

        gvc_mixer_stream_set_port (stream, "b");
        g_assert_null (gvc_mixer_stream_get_port (stream));
        g_object_unref (stream);
}

static void
test_lookup_port_missing (void)
{
        GvcMixerControl *control = gvc_mixer_control_new ("test");
        GvcMixerStream *stream = stream_new (FALSE);
        GvcMixerUIDevice *device = add_device (control, stream, "a");

        gvc_mixer_stream_set_port (stream, "a");
        g_assert_true (gvc_mixer_control_lookup_device_from_stream (control, stream) == device);

        gvc_mixer_stream_set_port (stream, "b");
        g_assert_null (gvc_mixer_control_lookup_device_from_stream (control, stream));
        g_object_unref (stream);
}

/* a missing port is not the port of a device without ports */
static void
test_lookup_portless_device (void)
{
        GvcMixerControl *control = gvc_mixer_control_new ("test");
        GvcMixerStream *stream = stream_new (FALSE);

        add_device (control, stream, NULL);
        gvc_mixer_stream_set_port (stream, "b");
        g_assert_null (gvc_mixer_control_lookup_device_from_stream (control, stream));
        g_object_unref (stream);
}

/* the default source moves to a port that is not in its list */
static void
test_source_port_notify (void)
{
        GvcMixerControl *control = gvc_mixer_control_new ("test");
        GvcMixerStream *stream = stream_new (TRUE);

        add_device (control, stream, "a");
        gvc_mixer_stream_set_port (stream, "b");
        on_default_source_port_notify (G_OBJECT (stream), NULL, control);
        g_object_unref (stream);
}

static const struct {
        const char *path;
        void (*func) (void);
} cases[] = {
        { "/gvc/port-missing", test_port_missing },
        { "/gvc/lookup-port-missing", test_lookup_port_missing },
        { "/gvc/lookup-portless-device", test_lookup_portless_device },
        { "/gvc/source-port-notify", test_source_port_notify },
};

static void
run_case (gconstpointer data)
{
        const typeof (cases[0]) *c = data;

        if (g_test_subprocess ()) {
                c->func ();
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
