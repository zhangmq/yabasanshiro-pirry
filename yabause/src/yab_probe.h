/*  TEMPORARY probe switchboard, shared by both backends.
 *
 *  A libretro core gets no environment from the front end, so a getenv() switch
 *  only works when something else owns the process.  A/B runs on the device
 *  therefore needed one build per configuration -- and a build changes the
 *  binary, which is exactly what an A/B is supposed to hold constant.
 *
 *  This reads one small text file instead, rewritten by the harness between
 *  runs: same binary, same code, one variable at a time.  Both renderers read
 *  it, so a bucket (layers, sprite composite, back screen) can be dropped on
 *  either side and the two numbers compared.
 *
 *  Format: tokens separated by spaces, commas or newlines; "name" or
 *  "name=value".  Read once, on first use.  A missing file means every switch
 *  is off, i.e. normal behaviour.
 *
 *  Nothing here is part of the renderer: it goes away with the probes it serves.
 */
#ifndef YAB_PROBE_H
#define YAB_PROBE_H

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define YAB_PROBE_FILE "/storage/emulated/0/Android/data/com.retroarch/files/yabvk.txt"

/* TEMPORARY probe: how much time the four pipeline-creation sites spend, and how
   many pipelines get created, so a launch can be compared with the next one
   (does the driver cache them itself, or does every launch recompile?). */
extern double yab_pipe_ms;
extern int yab_pipe_n;

static const char *yab_probe_text(void)
{
   static char buf[512];
   static int done = 0;
   if (!done) {
      FILE *f;
      size_t n;
      done = 1;
      f = fopen(YAB_PROBE_FILE, "rb");
      if (f != NULL) {
         n = fread(buf, 1, sizeof(buf) - 1, f);
         buf[n] = '\0';
         fclose(f);
         /* A file ending in a newline would otherwise put the closing quote of
            the log line on a line of its own. */
         while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
            buf[--n] = '\0';
      }
   }
   return buf;
}

static int yab_probe_token_start(const char *s, const char *p)
{
   if (p == s)
      return 1;
   switch (p[-1]) {
   case ' ': case '\t': case '\n': case '\r': case ',': case ';':
      return 1;
   default:
      return 0;
   }
}

static int yab_probe_token_end(char c)
{
   return c == '\0' || c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
          c == ',' || c == ';' || c == '=';
}

/* true when <name> is present as a whole token */
static int yab_probe_flag(const char *name)
{
   const char *s = yab_probe_text();
   size_t n = strlen(name);
   const char *p;
   for (p = s; (p = strstr(p, name)) != NULL; p += n)
      if (yab_probe_token_start(s, p) && yab_probe_token_end(p[n]))
         return 1;
   return 0;
}

/* value of "name=value", or NULL */
static const char *yab_probe_value(const char *name)
{
   static char out[64];
   const char *s = yab_probe_text();
   size_t n = strlen(name);
   const char *p;
   for (p = s; (p = strstr(p, name)) != NULL; p += n) {
      const char *v;
      size_t i = 0;
      if (!yab_probe_token_start(s, p) || p[n] != '=')
         continue;
      v = p + n + 1;
      while (v[i] != '\0' && !yab_probe_token_end(v[i]) && i + 1 < sizeof(out)) {
         out[i] = v[i];
         i++;
      }
      out[i] = '\0';
      return out;
   }
   return NULL;
}

static int yab_probe_int(const char *name, int fallback)
{
   const char *v = yab_probe_value(name);
   return v != NULL ? atoi(v) : fallback;
}

#endif /* YAB_PROBE_H */
