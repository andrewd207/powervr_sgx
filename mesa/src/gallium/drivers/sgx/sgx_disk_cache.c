/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/* compiled programs on disk (sgx_disk_cache.h) */

#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_serialize.h"
#include "util/blob.h"
#include "util/build_id.h"
#include "util/hex.h"
#include "util/mesa-blake3.h"

#include "sgx_compiler.h"
#include "sgx_core.h"
#include "sgx_disk_cache.h"
#include "sgx_screen.h"

extern char **environ;

/* the environment that can change a program */
#define CACHE_ENV_SGX "SGX_"
#define CACHE_ENV_NIR "NIR_"
/* the part of it that makes the compiler print */
#define CACHE_ENV_COMPILER      "SGX_COMPILER_"
#define CACHE_ENV_COMPILE_TIMES "SGX_COMPILE_TIMES="

/* an entry: this, then n_code and n_code1 words, then n_blocks and n_blocks1 blocks. The key
 * holds the build, so the structures are the reader's own */
struct cache_entry {
   uint32_t size; /* of the whole entry, in bytes */
   struct sgx_shader shader; /* its pointers NULL */
};

static bool
has_prefix(const char *s, const char *prefix)
{
   return !strncmp(s, prefix, strlen(prefix));
}

static void
hash_env(blake3_hasher *h)
{
   for (char **e = environ; e && *e; e++)
      if (has_prefix(*e, CACHE_ENV_SGX) || has_prefix(*e, CACHE_ENV_NIR))
         _mesa_blake3_update(h, *e, strlen(*e) + 1);
}

static bool
env_prints(void)
{
   for (char **e = environ; e && *e; e++)
      if (has_prefix(*e, CACHE_ENV_COMPILER) || has_prefix(*e, CACHE_ENV_COMPILE_TIMES))
         return true;
   return false;
}

/* whether nir names only variables it has: the driver's texture lowering can leave a dead deref of
 * one it removed, which nir_serialize cannot write. Such a program is compiled each time */
static bool
serializable(const struct nir_shader *nir)
{
   nir_foreach_function_impl (impl, nir) {
      nir_foreach_block (block, impl) {
         nir_foreach_instr (instr, block) {
            if (instr->type != nir_instr_type_deref)
               continue;

            const nir_deref_instr *deref = nir_instr_as_deref(instr);
            bool found = deref->deref_type != nir_deref_type_var;

            if (found)
               continue;
            nir_foreach_variable_in_shader (var, nir)
               found |= var == deref->var;
            nir_foreach_function_temp_variable (var, impl)
               found |= var == deref->var;
            if (!found)
               return false;
         }
      }
   }
   return true;
}

void
sgx_disk_cache_init(struct sgx_screen *screen)
{
   screen->disk_cache = NULL;
#if defined(ENABLE_SHADER_CACHE) && HAVE_BUILD_ID
   const struct build_id_note *note = build_id_find_nhdr_for_addr(sgx_disk_cache_init);
   blake3_hasher h;
   blake3_hash hash;
   char id[BLAKE3_HEX_LEN];

   if ((sgx_drv_debug & SGX_DEBUG_NO_DISK_CACHE) || screen->core->usse != SGX_USSE2 || !note)
      return;
   _mesa_blake3_init(&h);
   _mesa_blake3_update(&h, build_id_data(note), build_id_length(note));
   _mesa_blake3_final(&h, hash);
   _mesa_blake3_format(id, hash);
   screen->disk_cache = disk_cache_create(screen->name, id, sgx_drv_debug);
#endif
}

bool
sgx_disk_cache_key(struct disk_cache *cache, const struct nir_shader *nir,
                   const struct sgx_compile_options *opts, const struct sgx_varyings *vary,
                   cache_key key)
{
   if (!cache || opts->verbose || !opts->usse2 || env_prints() || !serializable(nir))
      return false;

   struct sgx_compile_options o;
   struct blob blob;
   blake3_hasher h;
   blake3_hash hash;

   blob_init(&blob);
   nir_serialize(&blob, nir, false);
   if (blob.out_of_memory) {
      blob_finish(&blob);
      return false;
   }
   _mesa_blake3_init(&h);
   /* (the environment as it is now: the knobs are read at each compile) */
   hash_env(&h);
   /* the options: their bytes, the pointers in them as whether they are set, then what they
    * point to. The layout's answers come from the NIR (sgx_program.c layout_place) */
   memcpy(&o, opts, sizeof(o));
   o.layout = NULL;
   o.uniform_values = NULL;
   o.uniform_distinct = NULL;
   o.dep_tex_words = NULL;
   _mesa_blake3_update(&h, &o, sizeof(o));

   const uint8_t set[] = {opts->layout != NULL, opts->uniform_values != NULL,
                          opts->uniform_distinct != NULL, opts->dep_tex_words != NULL,
                          vary != NULL};

   _mesa_blake3_update(&h, set, sizeof(set));
   if (opts->uniform_values)
      _mesa_blake3_update(&h, opts->uniform_values,
                          opts->uniform_dwords * sizeof(*opts->uniform_values));
   if (opts->uniform_distinct)
      _mesa_blake3_update(&h, opts->uniform_distinct,
                          opts->uniform_dwords * sizeof(*opts->uniform_distinct));
   u_foreach_bit (u, opts->dep_tex_words ? opts->dep_tex_mask : 0)
      _mesa_blake3_update(&h, opts->dep_tex_words[u], sizeof(opts->dep_tex_words[u]));
   if (vary)
      _mesa_blake3_update(&h, vary, sizeof(*vary));
   _mesa_blake3_update(&h, blob.data, blob.size);
   _mesa_blake3_final(&h, hash);
   blob_finish(&blob);
   /* (with the cache's own key: the build, the core, the driver's flags) */
   disk_cache_compute_key(cache, hash, sizeof(hash), key);
   return true;
}

/* n elements of size bytes from *at on, in memory of their own (NULL for none) */
static void *
take(const uint8_t **at, unsigned n, size_t size, bool *ok)
{
   void *p = n ? malloc(n * size) : NULL;

   if (n && !p)
      *ok = false;
   if (p)
      memcpy(p, *at, n * size);
   *at += n * size;
   return p;
}

static size_t
entry_size(const struct sgx_shader *s)
{
   return sizeof(struct cache_entry) + ((size_t)s->n_code + s->n_code1) * sizeof(*s->code) +
          ((size_t)s->n_blocks + s->n_blocks1) * sizeof(*s->blocks);
}

bool
sgx_disk_cache_load(struct disk_cache *cache, const cache_key key, struct sgx_shader *out)
{
   struct cache_entry e;
   size_t size = 0;
   uint8_t *data = disk_cache_get(cache, key, &size);
   bool ok = true;

   if (!data)
      return false;
   if (size >= sizeof(e))
      memcpy(&e, data, sizeof(e));
   if (size < sizeof(e) || e.size != size || entry_size(&e.shader) != size) {
      free(data);
      return false;
   }

   const uint8_t *at = data + sizeof(e);

   *out = e.shader;
   out->code = take(&at, out->n_code, sizeof(*out->code), &ok);
   out->code1 = take(&at, out->n_code1, sizeof(*out->code1), &ok);
   out->blocks = take(&at, out->n_blocks, sizeof(*out->blocks), &ok);
   out->blocks1 = take(&at, out->n_blocks1, sizeof(*out->blocks1), &ok);
   out->log = NULL;
   free(data);
   if (!ok)
      sgx_shader_free(out);
   return ok;
}

void
sgx_disk_cache_store(struct disk_cache *cache, const cache_key key, const struct sgx_shader *out)
{
   const size_t size = entry_size(out);
   uint8_t *data = calloc(1, size), *at = data;
   struct cache_entry e;

   if (!data)
      return;
   memset(&e, 0, sizeof(e));
   e.size = size;
   memcpy(&e.shader, out, sizeof(e.shader));
   e.shader.code = e.shader.code1 = NULL;
   e.shader.blocks = e.shader.blocks1 = NULL;
   e.shader.log = NULL;
   memcpy(at, &e, sizeof(e));
   at += sizeof(e);

   const struct {
      const void *p;
      size_t bytes;
   } parts[] = {
      {out->code, out->n_code * sizeof(*out->code)},
      {out->code1, out->n_code1 * sizeof(*out->code1)},
      {out->blocks, out->n_blocks * sizeof(*out->blocks)},
      {out->blocks1, out->n_blocks1 * sizeof(*out->blocks1)},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(parts); i++) {
      if (parts[i].bytes)
         memcpy(at, parts[i].p, parts[i].bytes);
      at += parts[i].bytes;
   }
   disk_cache_put(cache, key, data, size, NULL);
   free(data);
}
