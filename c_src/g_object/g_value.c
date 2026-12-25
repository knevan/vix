#include <glib-object.h>
#include <string.h>

#include "../utils.h"
#include "../vips_boxed.h"

#include "g_boxed.h"
#include "g_object.h"
#include "g_param_spec.h"
#include "g_value.h"

static VixResult set_enum(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  int value;
  VixResult res;

  if (!enif_get_int(env, term, &value)) {
    SET_ERROR_RESULT(env, "failed to get enum int value from erl term", res);
    return res;
  }

  GEnumClass *enum_class = g_type_class_ref(G_VALUE_TYPE(gvalue));
  bool valid = g_enum_get_value(enum_class, value) != NULL;
  g_type_class_unref(enum_class);
  if (!valid) {
    SET_ERROR_RESULT(env, "unknown enum value", res);
    return res;
  }

  g_value_set_enum(gvalue, value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_flags(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  guint value;
  VixResult res;

  if (!enif_get_uint(env, term, &value)) {
    SET_ERROR_RESULT(env, "failed to get flag int value from erl term", res);
    return res;
  }

  GFlagsClass *flags_class = g_type_class_ref(G_VALUE_TYPE(gvalue));
  guint unknown = value & ~flags_class->mask;
  g_type_class_unref(flags_class);
  if (unknown) {
    SET_ERROR_RESULT(env, "unknown flag value", res);
    return res;
  }

  g_value_set_flags(gvalue, value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_boolean(ErlNifEnv *env, ERL_NIF_TERM term,
                             GValue *gvalue) {
  VixResult res;

  if (enif_is_identical(term, ATOM_TRUE)) {
    g_value_set_boolean(gvalue, true);
  } else if (enif_is_identical(term, ATOM_FALSE)) {
    g_value_set_boolean(gvalue, false);
  } else if (!enif_is_atom(env, term)) {
    SET_ERROR_RESULT(env, "failed to get atom", res);
    return res;
  } else {
    SET_ERROR_RESULT(env, "invalid atom value, value must be :true or :false",
                     res);
    return res;
  }

  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_int(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  int int_value;
  VixResult res;

  if (!enif_get_int(env, term, &int_value)) {
    SET_ERROR_RESULT(env, "failed to get int from erl term", res);
    return res;
  }

  g_value_set_int(gvalue, int_value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_uint(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  unsigned int uint_value;
  VixResult res;

  if (!enif_get_uint(env, term, &uint_value)) {
    SET_ERROR_RESULT(env, "failed to get uint from erl term", res);
    return res;
  }

  g_value_set_uint(gvalue, uint_value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_int64(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  ErlNifSInt64 int64_value;
  VixResult res;

  if (!enif_get_int64(env, term, &int64_value)) {
    SET_ERROR_RESULT(env, "failed to get int64 from erl term", res);
    return res;
  }

  g_value_set_int64(gvalue, int64_value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_string(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  ErlNifBinary bin;
  VixResult res;

  if (!inspect_string(env, term, &bin)) {
    SET_ERROR_RESULT(env, "invalid NUL-terminated string", res);
    return res;
  }

  g_value_set_string(gvalue, (const gchar *)bin.data);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_uint64(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  ErlNifUInt64 uint64_value;
  VixResult res;

  if (!enif_get_uint64(env, term, &uint64_value)) {
    SET_ERROR_RESULT(env, "failed to get uint64 from erl term", res);
    return res;
  }

  g_value_set_uint64(gvalue, uint64_value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_double(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  double double_value;
  VixResult res;

  if (!enif_get_double(env, term, &double_value)) {
    SET_ERROR_RESULT(env, "failed to get double from erl term", res);
    return res;
  }

  g_value_set_double(gvalue, double_value);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_boxed(ErlNifEnv *env, ERL_NIF_TERM term, GValue *gvalue) {
  GType type = G_VALUE_TYPE(gvalue);
  gpointer ptr = NULL;
  VixResult res;

  if (enif_is_list(env, term)) {
    if (type == VIPS_TYPE_ARRAY_DOUBLE) {
      ptr = vix_erl_list_to_vips_double_array(env, term);
    } else if (type == VIPS_TYPE_ARRAY_INT) {
      ptr = vix_erl_list_to_vips_int_array(env, term);
    } else if (type == VIPS_TYPE_ARRAY_IMAGE) {
      ptr = vix_erl_list_to_vips_image_array(env, term);
    }

    if (ptr != NULL) {
      g_value_take_boxed(gvalue, ptr);
      SET_VIX_RESULT(res, ATOM_OK);
      return res;
    }

    SET_ERROR_RESULT(env, "failed to get boxed array from erl list", res);
    return res;
  }

  ptr = erl_term_to_g_boxed(env, term, type);
  if (!ptr) {
    SET_ERROR_RESULT(env, "failed to get boxed pointer from erl term", res);
    return res;
  }

  g_value_set_boxed(gvalue, ptr);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

static VixResult set_g_object(ErlNifEnv *env, ERL_NIF_TERM term,
                              GValue *gvalue) {
  GObject *obj;
  VixResult res;

  obj = erl_term_to_g_object(env, term, G_VALUE_TYPE(gvalue));
  if (!obj) {
    SET_ERROR_RESULT(env, "failed to get GObject argument", res);
    return res;
  }

  g_value_set_object(gvalue, obj);
  SET_VIX_RESULT(res, ATOM_OK);
  return res;
}

VixResult set_g_value_from_erl_term(ErlNifEnv *env, GParamSpec *pspec,
                                    ERL_NIF_TERM term, GValue *gvalue) {
  VixResult res;
  GType value_type = G_PARAM_SPEC_VALUE_TYPE(pspec);

  g_value_init(gvalue, value_type);

  switch (G_TYPE_FUNDAMENTAL(value_type)) {
  case G_TYPE_ENUM:
    return set_enum(env, term, gvalue);
  case G_TYPE_BOOLEAN:
    return set_boolean(env, term, gvalue);
  case G_TYPE_UINT64:
    return set_uint64(env, term, gvalue);
  case G_TYPE_DOUBLE:
    return set_double(env, term, gvalue);
  case G_TYPE_INT:
    return set_int(env, term, gvalue);
  case G_TYPE_UINT:
    return set_uint(env, term, gvalue);
  case G_TYPE_INT64:
    return set_int64(env, term, gvalue);
  case G_TYPE_STRING:
    return set_string(env, term, gvalue);
  case G_TYPE_BOXED:
    return set_boxed(env, term, gvalue);
  case G_TYPE_OBJECT:
    return set_g_object(env, term, gvalue);
  case G_TYPE_FLAGS:
    return set_flags(env, term, gvalue);
  default:
    SET_ERROR_RESULT(env, "unknown pspec", res);
    return res;
  }
}

static VixResult get_enum(ErlNifEnv *env, GValue *gvalue) {
  gint enum_int;

  enum_int = g_value_get_enum(gvalue);
  return vix_result(enif_make_int(env, enum_int));
}

static VixResult get_enum_as_atom(ErlNifEnv *env, GValue *gvalue) {
  gint enum_int;
  ERL_NIF_TERM enum_term;
  GEnumClass *enum_class;
  GEnumValue *enum_value;

  enum_class = g_type_class_ref(G_VALUE_TYPE(gvalue));

  enum_int = g_value_get_enum(gvalue);
  enum_value = g_enum_get_value(enum_class, enum_int);
  if (!enum_value) {
    VixResult res;
    g_type_class_unref(enum_class);
    SET_ERROR_RESULT(env, "unknown enum value", res);
    return res;
  }
  enum_term = enif_make_atom(env, enum_value->value_name);

  g_type_class_unref(enum_class);
  return vix_result(enum_term);
}

static VixResult get_flags(ErlNifEnv *env, GValue *gvalue) {
  return vix_result(enif_make_uint(env, g_value_get_flags(gvalue)));
}

static VixResult get_flags_as_atoms(ErlNifEnv *env, GValue *gvalue) {
  guint flags;
  guint flag;
  ERL_NIF_TERM flags_list;
  ERL_NIF_TERM flag_term;
  GFlagsClass *flags_class;
  GFlagsValue *flags_value;
  int bit_pos;

  flags_list = enif_make_list(env, 0);

  flags_class = g_type_class_ref(G_VALUE_TYPE(gvalue));
  flags = g_value_get_flags(gvalue);

  bit_pos = 0;

  while (flags > 0) {
    if (flags & 0x01) {
      flag = 1U << bit_pos;

      flags_value = g_flags_get_first_value(flags_class, flag);
      if (!flags_value) {
        VixResult res;
        g_type_class_unref(flags_class);
        SET_ERROR_RESULT(env, "unknown flag value", res);
        return res;
      }
      flag_term = enif_make_atom(env, flags_value->value_name);

      flags_list = enif_make_list_cell(env, flag_term, flags_list);
    }

    bit_pos++;
    flags = flags >> 1;
  }

  g_type_class_unref(flags_class);
  return vix_result(flags_list);
}

static VixResult get_boolean(ErlNifEnv *env, GValue *gvalue) {
  bool bool_value;

  bool_value = g_value_get_boolean(gvalue);
  if (bool_value)
    return vix_result(ATOM_TRUE);
  else
    return vix_result(ATOM_FALSE);
}

static VixResult get_int(ErlNifEnv *env, GValue *gvalue) {
  int int_value;

  int_value = g_value_get_int(gvalue);
  return vix_result(enif_make_int(env, int_value));
}

static VixResult get_uint(ErlNifEnv *env, GValue *gvalue) {
  unsigned int uint_value;

  uint_value = g_value_get_uint(gvalue);
  return vix_result(enif_make_uint(env, uint_value));
}

static VixResult get_int64(ErlNifEnv *env, GValue *gvalue) {
  ErlNifSInt64 int64_value;

  int64_value = g_value_get_int64(gvalue);
  return vix_result(enif_make_int64(env, int64_value));
}

static VixResult get_string_as_binary(ErlNifEnv *env, GValue *gvalue) {
  const gchar *str;
  VixResult res;

  str = g_value_get_string(gvalue);

  if (str != NULL) {
    SET_VIX_RESULT(res, make_binary(env, str));
  } else {
    res.is_success = false;
    res.result = ATOM_NULL_VALUE;
  }

  return res;
}

static VixResult get_uint64(ErlNifEnv *env, GValue *gvalue) {
  ErlNifUInt64 uint64_value;

  uint64_value = g_value_get_uint64(gvalue);
  return vix_result(enif_make_uint64(env, uint64_value));
}

static VixResult get_double(ErlNifEnv *env, GValue *gvalue) {
  double double_value;

  double_value = g_value_get_double(gvalue);

  /*
   * NOTE: erlang does not support NaN & infinity, we only handle finite double
   * value. see: https://erlang.org/doc/man/erl_nif.html#enif_make_double
   */
  return vix_result(enif_make_double(env, double_value));
}

static VixResult get_boxed(ErlNifEnv *env, GValue *gvalue) {
  gpointer ptr;
  GType type;
  VixResult res;

  // duplicate value so that we can free it ourselves
  ptr = g_value_dup_boxed(gvalue);

  if (ptr != NULL) {
    type = G_VALUE_TYPE(gvalue);
    SET_VIX_RESULT(res, boxed_to_erl_term(env, ptr, type));
  } else {
    res.is_success = false;
    res.result = ATOM_NULL_VALUE;
  }

  return res;
}

static VixResult get_g_object(ErlNifEnv *env, GValue *gvalue) {
  GObject *obj;
  VixResult res;

  obj = g_value_get_object(gvalue);

  if (obj != NULL) {
    // explicitly get a ref for the output property so that we can
    // unref all output objects of the operation at once
    g_object_ref(obj);
    SET_VIX_RESULT(res, g_object_to_erl_term(env, obj));
  } else {
    res.is_success = false;
    res.result = ATOM_NULL_VALUE;
  }

  return res;
}

VixResult get_erl_term_from_g_object_property(ErlNifEnv *env, GObject *obj,
                                              const char *name,
                                              GParamSpec *pspec) {
  GValue gvalue = {0};
  VixResult res;
  GType value_type = G_PARAM_SPEC_VALUE_TYPE(pspec);

  g_value_init(&gvalue, value_type);
  g_object_get_property(obj, name, &gvalue);

  switch (G_TYPE_FUNDAMENTAL(value_type)) {
  case G_TYPE_ENUM:
    res = get_enum(env, &gvalue);
    break;
  case G_TYPE_BOOLEAN:
    res = get_boolean(env, &gvalue);
    break;
  case G_TYPE_UINT64:
    res = get_uint64(env, &gvalue);
    break;
  case G_TYPE_DOUBLE:
    res = get_double(env, &gvalue);
    break;
  case G_TYPE_INT:
    res = get_int(env, &gvalue);
    break;
  case G_TYPE_UINT:
    res = get_uint(env, &gvalue);
    break;
  case G_TYPE_INT64:
    res = get_int64(env, &gvalue);
    break;
  case G_TYPE_STRING:
    res = get_string_as_binary(env, &gvalue);
    break;
  case G_TYPE_BOXED:
    res = get_boxed(env, &gvalue);
    break;
  case G_TYPE_OBJECT:
    res = get_g_object(env, &gvalue);
    break;
  case G_TYPE_FLAGS:
    res = get_flags(env, &gvalue);
    break;
  default:
    SET_ERROR_RESULT(env, "unknown pspec", res);
    break;
  }

  g_value_unset(&gvalue);
  return res;
}

VixResult g_value_to_erl_term(ErlNifEnv *env, GValue gvalue) {
  VixResult res;
  GType type;

  type = G_VALUE_TYPE(&gvalue);

  debug("G_VALUE_TYPE: %s", g_type_name(type));

  switch (G_TYPE_FUNDAMENTAL(type)) {
  case G_TYPE_BOOLEAN:
    res = get_boolean(env, &gvalue);
    break;
  case G_TYPE_UINT64:
    res = get_uint64(env, &gvalue);
    break;
  case G_TYPE_DOUBLE:
    res = get_double(env, &gvalue);
    break;
  case G_TYPE_INT:
    res = get_int(env, &gvalue);
    break;
  case G_TYPE_UINT:
    res = get_uint(env, &gvalue);
    break;
  case G_TYPE_INT64:
    res = get_int64(env, &gvalue);
    break;
  case G_TYPE_STRING:
    res = get_string_as_binary(env, &gvalue);
    break;
  case G_TYPE_BOXED:
    res = get_boxed(env, &gvalue);
    break;
  case G_TYPE_ENUM:
    res = get_enum_as_atom(env, &gvalue);
    break;
  case G_TYPE_OBJECT:
    res = get_g_object(env, &gvalue);
    break;
  case G_TYPE_FLAGS:
    res = get_flags_as_atoms(env, &gvalue);
    break;
  default:
    SET_ERROR_RESULT(env, "specified GValue type is not supported", res);
    break;
  }

  g_value_unset(&gvalue);
  return res;
}

VixResult erl_term_to_g_value(ErlNifEnv *env, GType type, ERL_NIF_TERM term,
                              GValue *gvalue) {
  VixResult res;

  debug("G_VALUE_TYPE: %s", g_type_name(type));

  g_value_init(gvalue, type);

  switch (G_TYPE_FUNDAMENTAL(type)) {
  case G_TYPE_BOOLEAN:
    return set_boolean(env, term, gvalue);
  case G_TYPE_UINT64:
    return set_uint64(env, term, gvalue);
  case G_TYPE_DOUBLE:
    return set_double(env, term, gvalue);
  case G_TYPE_INT:
    return set_int(env, term, gvalue);
  case G_TYPE_UINT:
    return set_uint(env, term, gvalue);
  case G_TYPE_INT64:
    return set_int64(env, term, gvalue);
  case G_TYPE_STRING:
    return set_string(env, term, gvalue);
  case G_TYPE_BOXED:
    return set_boxed(env, term, gvalue);
  case G_TYPE_ENUM:
    return set_enum(env, term, gvalue);
  case G_TYPE_OBJECT:
    return set_g_object(env, term, gvalue);
  case G_TYPE_FLAGS:
    return set_flags(env, term, gvalue);
  default:
    SET_ERROR_RESULT(env, "specified GValue type is not supported", res);
    return res;
  }
}
