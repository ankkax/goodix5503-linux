/* Drives the goodix5503 driver the way fprintd + fprintd-verify do:
 * one FpDevice object for the whole run; for every attempt open the device,
 * identify against the enrolled print, cancel as soon as a result has been
 * reported (the client's VerifyStop), wait for completion, close.
 *
 * Usage: fpd_sim <attempts> [gap_ms]   (run where test-storage.variant is) */
#include <libfprint/fprint.h>
#include <stdio.h>
#include <stdlib.h>
#include "storage.h"

typedef struct
{
  GMainLoop    *loop;
  FpDevice     *dev;
  GPtrArray    *gallery;
  GCancellable *cancellable;
  int           attempt, attempts, gap_ms;
  gboolean      reported;
} Sim;

static gboolean start_attempt (gpointer data);

static gboolean
cancel_idle (gpointer data)
{
  Sim *sim = data;

  g_cancellable_cancel (sim->cancellable);
  return G_SOURCE_REMOVE;
}

static void
match_cb (FpDevice *dev, FpPrint *match, FpPrint *print, gpointer user_data, GError *error)
{
  Sim *sim = user_data;

  sim->reported = TRUE;
  printf ("RESULT %2d  %s\n", sim->attempt,
          error ? error->message : match ? "MATCH" : "NO MATCH");
  fflush (stdout);
  /* fprintd-verify calls VerifyStop right after the status signal */
  g_timeout_add (5, cancel_idle, sim);
}

static void
done_cb (GObject *source, GAsyncResult *res, gpointer user_data)
{
  Sim *sim = user_data;
  g_autoptr(GError) error = NULL;
  g_autoptr(FpPrint) match = NULL;
  g_autoptr(FpPrint) print = NULL;

  fp_device_identify_finish (sim->dev, res, &match, &print, &error);
  if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      printf ("RESULT %2d  ERROR %s\n", sim->attempt, error->message);
      fflush (stdout);
    }
  g_clear_error (&error);
  g_clear_object (&sim->cancellable);

  if (!fp_device_close_sync (sim->dev, NULL, &error))
    printf ("close failed: %s\n", error->message);

  if (sim->attempt >= sim->attempts)
    g_main_loop_quit (sim->loop);
  else
    g_timeout_add (sim->gap_ms, start_attempt, sim);
}

static gboolean
start_attempt (gpointer data)
{
  Sim *sim = data;
  g_autoptr(GError) error = NULL;

  sim->attempt++;
  sim->reported = FALSE;
  if (g_getenv ("FPD_SIM_NOTIFY"))
    {
      g_autofree gchar *cmd = g_strdup_printf ("notify-send -t 2500 -h string:x-canonical-private-synchronous:fpdsim 'Fingerprint test' 'Touch now  (%d of %d)'", sim->attempt, sim->attempts);
      g_spawn_command_line_async (cmd, NULL);
    }
  if (!fp_device_open_sync (sim->dev, NULL, &error))
    {
      printf ("open failed: %s\n", error->message);
      g_main_loop_quit (sim->loop);
      return G_SOURCE_REMOVE;
    }
  sim->cancellable = g_cancellable_new ();
  fp_device_identify (sim->dev, sim->gallery, sim->cancellable, match_cb, sim, NULL, done_cb, sim);
  return G_SOURCE_REMOVE;
}

int
main (int argc, char **argv)
{
  g_autoptr(FpContext) ctx = fp_context_new ();
  GPtrArray *devices = fp_context_get_devices (ctx);
  Sim sim = { 0 };
  g_autoptr(GError) error = NULL;
  FpPrint *print;

  if (devices->len == 0) { fprintf (stderr, "no device\n"); return 1; }
  sim.dev = g_ptr_array_index (devices, 0);
  sim.attempts = argc > 1 ? atoi (argv[1]) : 10;
  sim.gap_ms = argc > 2 ? atoi (argv[2]) : 50;

  /* storage.c needs an open device to build the print's key */
  if (!fp_device_open_sync (sim.dev, NULL, &error)) { fprintf (stderr, "open: %s\n", error->message); return 1; }
  print = print_data_load (sim.dev, FP_FINGER_RIGHT_INDEX);
  fp_device_close_sync (sim.dev, NULL, NULL);
  if (!print) { fprintf (stderr, "no enrolled print in test-storage.variant\n"); return 1; }

  sim.gallery = g_ptr_array_new_with_free_func (g_object_unref);
  g_ptr_array_add (sim.gallery, print);
  sim.loop = g_main_loop_new (NULL, FALSE);
  printf ("READY\n"); fflush (stdout);
  g_idle_add (start_attempt, &sim);
  g_main_loop_run (sim.loop);
  return 0;
}
