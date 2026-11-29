/* Extracts the enrolled images from a goodix5503 print.
 * Usage: printdump <print file | test-storage.variant> <outdir> */
#include <libfprint/fprint.h>
#include <stdio.h>
#include <string.h>

static int
dump (FpPrint *print, const char *outdir)
{
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GVariant) images = NULL;
  guint16 version;

  g_object_get (print, "fpi-data", &data, NULL);
  if (!data || !g_variant_is_of_type (data, G_VARIANT_TYPE ("(qaay)"))) { fprintf (stderr, "not a goodix5503 print\n"); return 1; }
  g_variant_get (data, "(q@aay)", &version, &images);
  printf ("driver %s, format version %u, %zu images\n", fp_print_get_driver (print), version, g_variant_n_children (images));
  g_mkdir_with_parents (outdir, 0700);
  for (gsize i = 0; i < g_variant_n_children (images); i++)
    {
      g_autoptr(GVariant) image = g_variant_get_child_value (images, i);
      gsize len; const guchar *bytes = g_variant_get_fixed_array (image, &len, 1);
      g_autofree gchar *path = g_strdup_printf ("%s/tmpl-%02zu.u8", outdir, i + 1);
      g_file_set_contents (path, (const gchar *) bytes, len, NULL);
    }
  return 0;
}

int
main (int argc, char **argv)
{
  g_autofree gchar *contents = NULL; gsize len; g_autoptr(GError) error = NULL;
  g_autoptr(FpPrint) print = NULL;

  if (!g_file_get_contents (argv[1], &contents, &len, &error)) { fprintf (stderr, "%s\n", error->message); return 1; }
  print = fp_print_deserialize ((const guchar *) contents, len, &error);
  if (!print)
    {
      /* maybe the examples' storage file: a{sv} of serialized prints */
      g_autoptr(GVariant) dict = g_variant_new_from_data (G_VARIANT_TYPE_VARDICT, contents, len, FALSE, NULL, NULL);
      GVariantIter it; gchar *key; GVariant *val;
      g_clear_error (&error);
      g_variant_iter_init (&it, dict);
      if (g_variant_iter_next (&it, "{sv}", &key, &val))
        {
          gsize slen; const guchar *sdata = g_variant_get_fixed_array (val, &slen, 1);
          print = fp_print_deserialize (sdata, slen, &error);
        }
    }
  if (!print) { fprintf (stderr, "could not read a print: %s\n", error ? error->message : "?"); return 1; }
  return dump (print, argv[2]);
}
