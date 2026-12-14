#include <glib-object.h>
#include <stdio.h>
#include <vips/vips.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "async.h"
#include "cleanup.h"
#include "utils.h"

#include "g_object/g_boxed.h"
#include "g_object/g_object.h"
#include "g_object/g_param_spec.h"
#include "g_object/g_type.h"
#include "pipe.h"
#include "vips_boxed.h"
#include "vips_foreign.h"
#include "vips_image.h"
#include "vips_interpolate.h"
#include "vips_operation.h"

#ifdef _WIN32
static HMODULE try_load_dll_from_rel(const wchar_t *base_dir,
                                     const wchar_t *rel_path) {
  wchar_t dll_path[MAX_PATH];
  int written = _snwprintf(dll_path, MAX_PATH, L"%ls\\%ls", base_dir, rel_path);
  if (written <= 0 || written >= MAX_PATH) {
    return NULL;
  }
  return LoadLibraryExW(dll_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

/* Pre-load libvips-42.dll (delay-loaded via /DELAYLOAD) from priv/precompiled_libvips/lib
 * or VIX_LIBVIPS_PREFIX before any Vips/GLib symbol is resolved. */
static void load_windows_libvips_dll(void) {
  HMODULE self = NULL;
  wchar_t mod_path[MAX_PATH];

  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCWSTR)&load_windows_libvips_dll, &self)) {
    DWORD len = GetModuleFileNameW(self, mod_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
      wchar_t *last_sep = wcsrchr(mod_path, L'\\');
      if (last_sep != NULL) {
        *last_sep = L'\0';
        if (try_load_dll_from_rel(
                mod_path, L"precompiled_libvips\\lib\\libvips-42.dll") != NULL) {
          return;
        }
      }
    }
  }

  wchar_t prefix[MAX_PATH];
  DWORD prefix_len = GetEnvironmentVariableW(L"VIX_LIBVIPS_PREFIX", prefix, MAX_PATH);
  if (prefix_len > 0 && prefix_len < MAX_PATH) {
    if (try_load_dll_from_rel(prefix, L"bin\\libvips-42.dll") != NULL) {
      return;
    }
    try_load_dll_from_rel(prefix, L"lib\\libvips-42.dll");
  }
}
#endif

static int get_optional_int(ErlNifEnv *env, ERL_NIF_TERM map, const char *key,
                            int default_value) {
  ERL_NIF_TERM val;
  int result;

  if (enif_get_map_value(env, map, enif_make_atom(env, key), &val) &&
      enif_get_int(env, val, &result)) {
    return result;
  }

  return default_value;
}

static gint64 get_optional_int64(ErlNifEnv *env, ERL_NIF_TERM map,
                                 const char *key, gint64 default_value) {
  ERL_NIF_TERM val;
  ErlNifSInt64 result;

  if (enif_get_map_value(env, map, enif_make_atom(env, key), &val) &&
      enif_get_int64(env, val, &result)) {
    return (gint64)result;
  }

  return default_value;
}

static int on_load(ErlNifEnv *env, void **priv, ERL_NIF_TERM load_info) {
#ifdef _WIN32
  load_windows_libvips_dll();
#endif

  if (VIPS_INIT("vix")) {
    error("Failed to initialize Vips");
    return 1;
  }

  ERL_NIF_TERM logger_level;
  ERL_NIF_TERM logger_level_key = enif_make_atom(env, "nif_logger_level");

  if (!enif_get_map_value(env, load_info, logger_level_key, &logger_level)) {
    error("Failed to fetch logger level config from map");
    return 1;
  }

  char log_level[20] = {0};
  if (enif_get_atom(env, logger_level, log_level, 19, ERL_NIF_LATIN1) < 1) {
    error("Failed to fetch logger level atom value");
    return 1;
  }

#ifdef DEBUG
  vips_leak_set(true);
  // when checking for leaks disable cache
  vips_cache_set_max(0);
#endif

  if (utils_init(env, log_level))
    return 1;

  if (nif_g_object_init(env))
    return 1;

  if (nif_g_param_spec_init(env))
    return 1;

  if (nif_g_boxed_init(env))
    return 1;

  if (nif_g_type_init(env))
    return 1;

  if (nif_vips_operation_init(env))
    return 1;

  if (nif_pipe_init(env))
    return 1;

  VixAsyncConfig async_config;
  async_config.max_running_jobs =
      get_optional_int(env, load_info, "async_max_running_jobs", 0);
  async_config.max_idle_threads =
      get_optional_int(env, load_info, "async_max_idle_threads", -1);
  async_config.idle_timeout_ms =
      get_optional_int64(env, load_info, "async_idle_timeout_ms", -1);

  int cleanup_threads = get_optional_int(env, load_info, "cleanup_threads", 0);

  if (vix_async_init(env, &async_config))
    return 1;

  // last, so a failed load never leaves the threads running
  return vix_cleanup_start(cleanup_threads);
}

// The threads run code from this library, so stop them before it is unloaded
static void on_unload(ErlNifEnv *env, void *priv) {
  vix_async_stop();
  vix_cleanup_stop();
}

static ERL_NIF_TERM nif_abi_version(ErlNifEnv *env, int argc,
                                    const ERL_NIF_TERM argv[]) {
  ASSERT_ARGC(argc, 0);
  return enif_make_int(env, 1);
}

static ErlNifFunc nif_funcs[] = {
    {"nif_abi_version", 0, nif_abi_version, 0},

    /* GObject */
    {"nif_g_object_type_name", 1, nif_g_object_type_name, 0},

    /* GType */
    {"nif_g_type_from_instance", 1, nif_g_type_from_instance, 0},
    {"nif_g_type_name", 1, nif_g_type_name, 0},

    /* VipsInterpolate */
    {"nif_interpolate_new", 1, nif_interpolate_new, 0},

    /* VipsImage */
    {"nif_image_new_from_file", 1, nif_image_new_from_file,
     ERL_NIF_DIRTY_JOB_IO_BOUND},
    {"nif_image_new_from_image", 2, nif_image_new_from_image, 0},
    {"nif_image_kill", 1, nif_image_kill, 0},
    {"nif_image_copy_memory", 1, nif_image_copy_memory,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_image_write_to_file", 2, nif_image_write_to_file,
     ERL_NIF_DIRTY_JOB_IO_BOUND},
    {"nif_image_write_to_buffer", 2, nif_image_write_to_buffer,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_image_new", 0, nif_image_new, 0},
    {"nif_image_new_temp_file", 1, nif_image_new_temp_file,
     ERL_NIF_DIRTY_JOB_IO_BOUND},
    {"nif_image_new_matrix_from_array", 5, nif_image_new_matrix_from_array, 0},
    {"nif_image_get_fields", 1, nif_image_get_fields, 0},
    {"nif_image_get_header", 2, nif_image_get_header, 0},
    {"nif_image_get_as_string", 2, nif_image_get_as_string, 0},
    {"nif_image_hasalpha", 1, nif_image_hasalpha, 0},
    {"nif_image_width", 1, nif_image_width, 0},
    {"nif_image_height", 1, nif_image_height, 0},
    {"nif_image_bands", 1, nif_image_bands, 0},
    {"nif_image_shape", 1, nif_image_shape, 0},
    {"nif_image_format", 1, nif_image_format, 0},
    {"nif_image_interpretation", 1, nif_image_interpretation, 0},
    {"nif_image_coding", 1, nif_image_coding, 0},
    {"nif_image_headers", 1, nif_image_headers, 0},
    {"nif_source_new_from_binary", 1, nif_source_new_from_binary, 0},
    {"nif_image_new_from_source", 2, nif_image_new_from_source,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_image_to_target_async", 4, nif_image_to_target_async, 0},
    {"nif_image_new_from_binary", 5, nif_image_new_from_binary, 0},
    {"nif_image_write_to_binary", 1, nif_image_write_to_binary,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_image_write_area_to_binary", 2, nif_image_write_area_to_binary,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},

    /* VipsImage UNSAFE */
    {"nif_image_update_metadata", 3, nif_image_update_metadata, 0},
    {"nif_image_set_metadata", 4, nif_image_set_metadata, 0},
    {"nif_image_remove_metadata", 2, nif_image_remove_metadata, 0},

    /* VipsOperation */
    {"nif_vips_operation_call", 2, nif_vips_operation_call,
     ERL_NIF_DIRTY_JOB_IO_BOUND},
    {"nif_vips_operation_call_cpu", 2, nif_vips_operation_call,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_vips_operation_call_async", 3, nif_vips_operation_call_async, 0},
    {"nif_vips_operation_get_arguments", 1, nif_vips_operation_get_arguments,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_vips_operation_list", 0, nif_vips_operation_list,
     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_vips_enum_list", 0, nif_vips_enum_list, ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"nif_vips_flag_list", 0, nif_vips_flag_list, ERL_NIF_DIRTY_JOB_CPU_BOUND},

    /* Vips */
    {"nif_vips_cache_set_max", 1, nif_vips_cache_set_max, 0},
    {"nif_vips_cache_get_max", 0, nif_vips_cache_get_max, 0},
    {"nif_vips_cache_get_size", 0, nif_vips_cache_get_size, 0},
    {"nif_vips_concurrency_set", 1, nif_vips_concurrency_set, 0},
    {"nif_vips_concurrency_get", 0, nif_vips_concurrency_get, 0},
    {"nif_vips_cache_set_max_files", 1, nif_vips_cache_set_max_files, 0},
    {"nif_vips_cache_get_max_files", 0, nif_vips_cache_get_max_files, 0},
    {"nif_vips_cache_set_max_mem", 1, nif_vips_cache_set_max_mem, 0},
    {"nif_vips_cache_get_max_mem", 0, nif_vips_cache_get_max_mem, 0},
    {"nif_vips_leak_set", 1, nif_vips_leak_set, 0},
    {"nif_vips_tracked_get_mem", 0, nif_vips_tracked_get_mem, 0},
    {"nif_vips_tracked_get_mem_highwater", 0, nif_vips_tracked_get_mem_highwater, 0},
    {"nif_vips_tracked_get_allocs", 0, nif_vips_tracked_get_allocs, 0},
    {"nif_vips_tracked_get_files", 0, nif_vips_tracked_get_files, 0},
    {"nif_vips_block_untrusted_set", 1, nif_vips_block_untrusted_set, 0},
    {"nif_vips_operation_block_set", 2, nif_vips_operation_block_set, 0},
    {"nif_vips_version", 0, nif_vips_version, 0},
    {"nif_vips_shutdown", 0, nif_vips_shutdown, 0},
    {"nif_vips_nickname_find", 1, nif_vips_nickname_find, 0},

    /* VipsBoxed */
    {"nif_int_array", 1, nif_int_array, 0},
    {"nif_image_array", 1, nif_image_array, 0},
    {"nif_double_array", 1, nif_double_array, 0},
    {"nif_vips_blob", 1, nif_vips_blob, 0},
    {"nif_vips_ref_string", 1, nif_vips_ref_string, 0},
    {"nif_vips_int_array_to_erl_list", 1, nif_vips_int_array_to_erl_list, 0},
    {"nif_vips_double_array_to_erl_list", 1, nif_vips_double_array_to_erl_list,
     0},
    {"nif_vips_image_array_to_erl_list", 1, nif_vips_image_array_to_erl_list,
     0},
    {"nif_vips_blob_to_erl_binary", 1, nif_vips_blob_to_erl_binary, 0},
    {"nif_vips_ref_string_to_erl_binary", 1, nif_vips_ref_string_to_erl_binary,
     0},

    /* VipsForeign */
    {"nif_foreign_find_load", 1, nif_foreign_find_load,
     ERL_NIF_DIRTY_JOB_IO_BOUND},
    {"nif_foreign_find_save", 1, nif_foreign_find_save, 0},
    {"nif_foreign_find_load_buffer", 1, nif_foreign_find_load_buffer, 0},
    {"nif_foreign_find_save_buffer", 1, nif_foreign_find_save_buffer, 0},
    {"nif_foreign_find_load_source", 1, nif_foreign_find_load_source, 0},
    {"nif_foreign_find_save_target", 1, nif_foreign_find_save_target, 0},
    {"nif_foreign_get_suffixes", 0, nif_foreign_get_suffixes, 0},
    {"nif_foreign_get_loader_suffixes", 0, nif_foreign_get_loader_suffixes, 0},
    {"nif_foreign_get_loaders", 0, nif_foreign_get_loaders, 0},

    /* Streaming output */
    {"nif_target_new", 0, nif_target_new, 0},
    {"nif_read", 2, nif_read, 0}};

ERL_NIF_INIT(Elixir.Vix.Nif, nif_funcs, &on_load, NULL, NULL, &on_unload)
