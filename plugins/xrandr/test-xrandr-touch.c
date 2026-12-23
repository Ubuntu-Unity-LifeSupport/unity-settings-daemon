/* -*- Mode: C; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 8 -*-
 *
 * Tests of the xrandr manager's touchscreen mapping when the mapping program
 * cannot be run, ends before it is killed, or hangs. The manager's source is
 * included so that the program can be replaced; start() is not used, it
 * needs RandR, UPower and the plugin's settings.
 *
 * Each case runs in its own process: a failure used to abort the process.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "config.h"

#include <sys/wait.h>
#include <glib/gstdio.h>

#include "gsd-xrandr-manager.c"

static gboolean
wait_timeout_cb (gpointer data)
{
        *(gboolean *) data = TRUE;
        return G_SOURCE_REMOVE;
}

/* iterate until the manager's retry timer is gone, or ms have passed */
static gboolean
retry_gone_within (GsdXrandrManager *manager, guint ms)
{
        gboolean timed_out = FALSE;
        guint id = g_timeout_add (ms, wait_timeout_cb, &timed_out);

        while (!timed_out && g_main_context_find_source_by_user_data (NULL, manager) != NULL)
                g_main_context_iteration (NULL, TRUE);
        if (!timed_out)
                g_source_remove (id);
        return !timed_out;
}

static void
spin (guint ms)
{
        gboolean timed_out = FALSE;

        g_timeout_add (ms, wait_timeout_cb, &timed_out);
        while (!timed_out)
                g_main_context_iteration (NULL, TRUE);
}

static GsdXrandrManager *
manager_with_touchscreen (void)
{
        GsdXrandrManager *manager = g_object_new (GSD_TYPE_XRANDR_MANAGER, NULL);

        manager->priv->main_touchscreen_id = 9;
        return manager;
}

/* the mapping program is not installed */
static void
test_program_missing (void)
{
        GsdXrandrManager *manager = manager_with_touchscreen ();

        xinput_command = "/nonexistent/xinput";
        g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "Touchscreen mapping failed: *");
        g_assert_false (map_touch_to_output (manager, "eDP-1", TRUE));
        g_test_assert_expected_messages ();

        /* nothing was left to run later */
        g_assert_null (g_main_context_find_source_by_user_data (NULL, manager));
        g_object_unref (manager);
}

/* the program runs and ends: no kill, no retry */
static void
test_program_ends (void)
{
        GsdXrandrManager *manager = manager_with_touchscreen ();

        xinput_command = "/bin/true";
        g_assert_true (map_touch_to_output (manager, "eDP-1", TRUE));
        g_assert_nonnull (g_main_context_find_source_by_user_data (NULL, manager));
        g_assert_true (retry_gone_within (manager, 2000));
        /* a kill timer that was left would warn now */
        spin ((MAPPING_TIMEOUT + 1) * 1000);

        /* the child was reaped */
        g_assert_cmpint (waitpid (-1, NULL, WNOHANG), ==, -1);
        g_assert_cmpint (errno, ==, ECHILD);
        g_object_unref (manager);
}

/* the kill timer fires for a child that is already gone */
static void
test_kill_after_exit (void)
{
        TouchMappingPrivate data = { 0, 1, 0, FALSE };
        pid_t pid = fork ();

        if (pid == 0)
                _exit (0);
        g_assert_cmpint (pid, >, 0);
        g_assert_cmpint (waitpid (pid, NULL, 0), ==, pid);
        data.mapping_pid = pid;

        g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "Killing touchscreen mapping process *");
        g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "Failed to kill mapping process: *");
        g_assert_false (cb_mapping_child_kill (&data));
        g_test_assert_expected_messages ();

        g_assert_true (data.mapping_killed);
        g_assert_cmpuint (data.mapping_kill_id, ==, 0);
}

/* the program hangs: it is killed after MAPPING_TIMEOUT, and the retry
 * finds a manager that is not running */
static void
test_program_hangs (void)
{
        GsdXrandrManager *manager = manager_with_touchscreen ();
        GError *error = NULL;
        char *dir = g_dir_make_tmp ("usd-touch-XXXXXX", &error);
        char *program;

        g_assert_no_error (error);
        program = g_build_filename (dir, "hangs", NULL);
        g_file_set_contents (program, "#!/bin/sh\nexec sleep 60\n", -1, &error);
        g_assert_no_error (error);
        g_assert_cmpint (g_chmod (program, 0700), ==, 0);

        xinput_command = program;
        g_assert_false (manager->priv->running);
        g_test_expect_message (G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "Killing touchscreen mapping process *");
        g_assert_true (map_touch_to_output (manager, "eDP-1", TRUE));
        /* kill after MAPPING_TIMEOUT, retry RETRY_TIMEOUT later */
        g_assert_true (retry_gone_within (manager, (MAPPING_TIMEOUT + RETRY_TIMEOUT + 4) * 1000));
        g_test_assert_expected_messages ();

        g_assert_cmpint (waitpid (-1, NULL, WNOHANG), ==, -1);
        g_assert_cmpint (errno, ==, ECHILD);

        g_remove (program);
        g_rmdir (dir);
        g_free (program);
        g_free (dir);
        g_object_unref (manager);
}

static const struct {
        const char *path;
        void (*func) (void);
} cases[] = {
        { "/xrandr/touch/program-missing", test_program_missing },
        { "/xrandr/touch/program-ends", test_program_ends },
        { "/xrandr/touch/kill-after-exit", test_kill_after_exit },
        { "/xrandr/touch/program-hangs", test_program_hangs },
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
        gtk_test_init (&n_args, &args, NULL);

        for (i = 0; i < G_N_ELEMENTS (cases); i++)
                g_test_add_data_func (cases[i].path, &cases[i], run_case);

        return g_test_run ();
}
