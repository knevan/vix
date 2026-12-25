#include <glib-object.h>
#include <vips/vips.h>

#include "../cleanup.h"
#include "../utils.h"

#include "g_boxed.h"
#include "g_object.h"

ErlNifResourceType *G_BOXED_RT;

static GType TYPE_ARRAY_INT;
static GType TYPE_ARRAY_DOUBLE;
static GType TYPE_REF_STRING;
static GType TYPE_BLOB;

gpointer erl_term_to_g_boxed(ErlNifEnv *env, ERL_NIF_TERM term, GType type) {
  GBoxedResource *boxed_r = NULL;

  if (!enif_get_resource(env, term, G_BOXED_RT, (void **)&boxed_r) ||
      boxed_r->boxed_type != type)
    return NULL;

  return boxed_r->boxed_ptr;
}

bool erl_term_boxed_type(ErlNifEnv *env, ERL_NIF_TERM term, GType *type) {
  GBoxedResource *boxed_r = NULL;

  if (enif_get_resource(env, term, G_BOXED_RT, (void **)&boxed_r)) {
    (*type) = boxed_r->boxed_type;
    return true;
  }

  return false;
}

ERL_NIF_TERM boxed_to_erl_term(ErlNifEnv *env, gpointer ptr, GType type) {
  ERL_NIF_TERM term;
  GBoxedResource *boxed_r;

  boxed_r = enif_alloc_resource(G_BOXED_RT, sizeof(GBoxedResource));

  // TODO: use elixir-struct instead of c-struct, so that type
  // information is visible in elixir
  boxed_r->boxed_type = type;
  boxed_r->boxed_ptr = ptr;

  term = enif_make_resource(env, boxed_r);
  enif_release_resource(boxed_r);

  return term;
}

static void g_boxed_dtor(ErlNifEnv *env, void *obj) {
  GBoxedResource *boxed_r = (GBoxedResource *)obj;

  if (boxed_r->boxed_ptr != NULL) {
    GType type = boxed_r->boxed_type;

    if (type == TYPE_ARRAY_INT || type == TYPE_ARRAY_DOUBLE ||
        type == TYPE_REF_STRING || type == TYPE_BLOB) {
      g_boxed_free(type, boxed_r->boxed_ptr);
    } else {
      vix_cleanup_boxed(type, boxed_r->boxed_ptr);
    }
  }
}

int nif_g_boxed_init(ErlNifEnv *env) {
  TYPE_ARRAY_INT = VIPS_TYPE_ARRAY_INT;
  TYPE_ARRAY_DOUBLE = VIPS_TYPE_ARRAY_DOUBLE;
  TYPE_REF_STRING = VIPS_TYPE_REF_STRING;
  TYPE_BLOB = VIPS_TYPE_BLOB;

  G_BOXED_RT = enif_open_resource_type(
      env, NULL, "g_boxed_resource", (ErlNifResourceDtor *)g_boxed_dtor,
      ERL_NIF_RT_CREATE | ERL_NIF_RT_TAKEOVER, NULL);

  if (!G_BOXED_RT) {
    error("Failed to open g_boxed_resource");
    return 1;
  }

  return 0;
}
