# Tracking Plan: Windows Support untuk Vix

> **Referensi Issue:** [akash-akya/vix#79 — Add support for Windows](https://github.com/akash-akya/vix/issues/79)  
> **Target Repo:** `akash-akya/vix` (base saat ini: `v0.44.0`)  
> **Dependency Prebuilt:** `akash-akya/sharp-libvips` (tag saat ini: `v8.18.7-rc2`)

---

## 1. Analisis Kelayakan (Feasibility Assessment)

**Kesimpulan: Sangat memungkinkan (High Feasibility), dan jauh lebih bersih dibanding tahun 2023 saat issue #79 pertama kali dibuka.**

Berikut temuan faktual dari audit codebase `vix` dan fork `akash-akya/sharp-libvips`:

1. **Fork `akash-akya/sharp-libvips` SUDAH menyediakan binary Windows siap pakai**
   - Release `v8.18.7-rc2` di `akash-akya/sharp-libvips` sudah memiliki aset:
     - `sharp-libvips-win32-x64.tar.gz` (~8.6 MB)
     - `sharp-libvips-win32-arm64v8.tar.gz` (~7.8 MB)
     - `sharp-libvips-win32-ia32.tar.gz` (~8.6 MB)
   - Di `build/win.sh`, fork ini hanya men-repackage `vips-dev-{arch}-web-{ver}-static.zip` dari `libvips/build-win64-mxe` ke struktur:
     - `include/` (headers `vips/*` & `glib-2.0/*`)
     - `lib/glib-2.0/include/glibconfig.h`
     - `lib/libvips.lib` (MSVC import library)
     - `lib/libvips-42.dll` (single self-contained DLL; seluruh dependensi termasuk GLib/GObject sudah di-bundle)
   - **Verifikasi Simbol (`dumpbin /EXPORTS`):** Seluruh ~80+ simbol `vips_*` dan `g_*` / `g_object_*` / `g_mutex_*` / `g_cond_*` / `g_async_queue_*` / `g_thread_*` / `g_byte_array_*` yang dipakai `c_src/` **100% tersedia (0 missing symbols)** di `libvips-42.dll` maupun `libvips.lib`. Artinya, **tidak perlu memodifikasi atau rebuild fork `sharp-libvips` sama sekali** untuk mulai mendukung Windows!

2. **Blocker terbesar di masa lalu (`pipe.c` POSIX API) SUDAH HILANG**
   - Pada percobaan kontributor di 2023 (`mrdotb`), kompilasi gagal karena `pipe.c` memakai POSIX `pipe()`, `fcntl()`, `read()`, `write()`, `close()`.
   - Saat ini (`v0.44.0`), `c_src/pipe.c`, `c_src/async.c`, dan `c_src/cleanup.c` sudah ditulis ulang sepenuhnya memakai abstraksi cross-platform GLib (`GMutex`, `GCond`, `GByteArray`, `GThread`, `GAsyncQueue`, `GQueue`, `VipsTargetCustom`).
   - Hasil audit seluruh file di `c_src/`: **tidak ada satu pun header atau API POSIX tersisa** (`<unistd.h>`, `<fcntl.h>`, `<pthread.h>`, dll.).

3. **Fondasi awal di codebase sudah sebagian disiapkan**
   - `mix.exs` sudah memasukkan `precompiled_libvips/lib/*.dll` dan `precompiled_libvips/lib/*.lib` di `make_precompiler_priv_paths`, serta placeholder `{:win32, :nt} => %{}` di `cc_precompiler`.
   - `build_scripts/precompiler.exs` sudah memiliki fungsi `current_target({:win32, _})` yang mendeteksi arsitektur (`x86_64`, `aarch64`, `x86`) dan compiler (`msvc`/`gnu`), tinggal menambahkan mapping di `cast_target/1`.

4. **Yang benar-benar tersisa untuk dikerjakan**
   - Fix minor C11/MSVC portability (`ssize_t` → `size_t`, VLA → `#define` konstan, dan compiler warnings MSVC).
   - Build system Windows (`Makefile.win` + `c_src/Makefile.win` untuk `nmake` & `cl.exe`, plus update `mix.exs` package files & precompiler config).
   - Strategi runtime DLL loading di Windows (pengganti `rpath` Linux/macOS agar `vix.dll` selalu menemukan `libvips-42.dll`).
   - Mapping target Windows di `build_scripts/precompiler.exs`.
   - Verifikasi seluruh test suite di Windows + GitHub Actions CI & precompile workflow (`windows-latest`).

---

## 2. Keputusan Arsitektur & Reasoning

### A. Toolchain Windows: MSVC (`cl.exe` + `nmake`) sebagai primary target
- **Reasoning:**
  - Erlang/OTP resmi untuk Windows dibangun dengan MSVC (`:erlang.system_info(:c_compiler_used)` menghasilkan `{:msc, _}`), sehingga `cc_precompiler` mendeteksi triplet `x86_64-windows-msvc`.
  - `elixir_make` secara default di Windows menjalankan `nmake /F Makefile.win`.
  - `sharp-libvips-win32-*.tar.gz` memang menyertakan `lib/libvips.lib` (format MSVC import library) dan dipakai secara produksi oleh `sharp` (Node.js) dengan MSVC.
  - Mayoritas user Windows nanti cukup mengonsumsi precompiled NIF (`PRECOMPILED_NIF_AND_LIBVIPS`) tanpa perlu install Visual Studio Build Tools sama sekali.

### B. Strategi Runtime DLL Resolution (Pengganti `rpath`)
Di Linux (`$ORIGIN/precompiled_libvips/lib`) dan macOS (`@loader_path/precompiled_libvips/lib`), loader mencari `libvips-cpp` relatif terhadap `priv/vix.so`. **Windows tidak memiliki konsep `rpath`.**

Opsi yang dievaluasi:
1. **Opsi 1 (Rekomendasi Awal): Memperkaya `PATH` proses sementara di `Vix.Nif.load_nifs/0` sebelum `:erlang.load_nif/2`** (khusus `:os.type() == {:win32, _}`).
   - *Reasoning:* `libvips-42.dll` tetap berada di `priv/precompiled_libvips/lib/` sesuai `make_precompiler_priv_paths` di `mix.exs`. Tidak terkena limitasi `/DELAYLOAD` terhadap imported data symbols, bekerja untuk MSVC maupun MinGW, dan mudah mendukung `VIX_LIBVIPS_PREFIX` di mode `PLATFORM_PROVIDED_LIBVIPS`. Setelah `:erlang.load_nif/2` berhasil (DLL sudah ter-load di memori proses), `PATH` bisa dibiarkan atau di-restore jika aman (perlu verifikasi apakah libvips melakukan lazy `LoadLibrary` internal untuk modul/plugin).
2. **Opsi 2 (Alternatif): Menaruh/menyalin `libvips-42.dll` sejajar dengan `priv/vix.dll` + memverifikasi `LOAD_WITH_ALTERED_SEARCH_PATH` di OTP `erts`.**
   - *Reasoning:* Tidak menyentuh `PATH` proses sama sekali, tetapi mengubah layout `priv/` khusus Windows dan perlu memastikan `erlang:load_nif/2` di semua versi OTP target (25–29) menggunakan `LOAD_WITH_ALTERED_SEARCH_PATH`.
3. **Opsi 3 (Alternatif C-level): `/DELAYLOAD:libvips-42.dll` + `AddDllDirectory` di `DllMain`/`on_load`.**
   - *Reasoning:* Paling "native Win32", tapi rentan gagal link jika ada data symbol yang di-import dari GLib/libvips (MSVC linker error `LNK1194` untuk data imports pada `/DELAYLOAD`).

> **Keputusan (Terverifikasi di Phase 4):** Opsi 1 (`System.put_env("PATH", ...)` di Elixir) ternyata tidak dilihat oleh `LoadLibraryW` milik BEAM, dan Opsi 2 (menaruh DLL sejajar) juga gagal karena `LoadLibraryW` tanpa `LOAD_WITH_ALTERED_SEARCH_PATH` tidak mencari di folder `vix.dll`. **Opsi 3 (`/DELAYLOAD:libvips-42.dll` + `delayimp.lib` + `LoadLibraryExW` di `on_load` `c_src/vix.c`)** berhasil diuji tanpa error `LNK1194`, tanpa mutasi `PATH`, dan mempertahankan layout `priv/precompiled_libvips/lib/libvips-42.dll` apa adanya.

### C. Pemeliharaan Fork `sharp-libvips`
- **Reasoning:** Di issue #79, kekhawatiran utama maintainer (`akash-akya`) adalah tidak punya mesin Windows untuk testing & maintenance. Karena `akash-akya/sharp-libvips` sudah otomatis merilis `win32-{x64,arm64v8,ia32}` lewat `build/win.sh` (upstream `libvips/build-win64-mxe`), beban maintenance di sisi `vix` dapat ditekan seminimal mungkin dengan menambahkan job `windows-latest` di `.github/workflows/ci.yaml` dan `.github/workflows/precompile.yaml`.

---

## 3. Alur & Checklist Implementasi

### Phase 0 — Validasi Lingkungan & Baseline
> **Reasoning:** Memastikan toolchain lokal (`cl.exe`, `nmake`, Elixir/OTP) dan ekstraksi tarball Windows oleh `:erl_tar` berjalan mulus sebelum mengubah kode.

- [x] Verifikasi versi Erlang/OTP & NIF version lokal (`:erlang.system_info(:nif_version)` & `:erlang.system_info(:c_compiler_used)`) — **OTP 29, Elixir 1.20.2, NIF `2.18`, `{:msc, 1929}`, `cl.exe 19.44.35225` (x64)**
- [x] Verifikasi `mix deps.get` berjalan bersih di Windows — **OK (`cc_precompiler 0.1.11`, `elixir_make 0.10.1`)**
- [x] Verifikasi ekstraksi `sharp-libvips-win32-x64.tar.gz` melalui `:erl_tar.extract/2` di `build_scripts/precompiler.exs` tidak bermasalah dengan path separator / permissions Windows — **OK (`include`, `lib/libvips-42.dll`, `lib/libvips.lib`, `lib/glib-2.0/include/glibconfig.h` terekstrak bersih)**
- [x] Verifikasi header `lib/glib-2.0/include/glibconfig.h` dan `include/vips/vips.h` dapat di-include oleh MSVC `cl.exe /std:c11` tanpa error fatal — **OK (exit code 0)**

---

### Phase 1 — Portabilitas Kode C (`c_src/`) untuk MSVC + C11
> **Reasoning:** GCC/Clang di POSIX mengizinkan ekstensi GNU (`ssize_t` tanpa guard, VLA dari `const int` / global `int`), sedangkan MSVC `cl.exe` menolak keduanya secara keras (compile error). Perbaikan ini juga membuat kode lebih patuh standar ISO C11 untuk semua platform (Linux/macOS/Windows).

- [x] Ganti semua penggunaan POSIX `ssize_t` (yang menampung hasil `strlen`) menjadi standar C `size_t`:
  - [x] `c_src/utils.c` (`make_binary`)
  - [x] `c_src/vips_image.c` (`nif_image_get_fields`, `nif_image_get_as_string`)
  - [x] `c_src/vips_foreign.c` (`nif_foreign_get_suffixes`, `nif_foreign_get_loader_suffixes`)
  - [x] `c_src/g_object/g_value.c` (`get_string_as_binary`)
- [x] Hilangkan VLA (Variable Length Arrays) agar valid di MSVC:
  - [x] `c_src/vips_image.c`: ubah `const int MAX_HEADER_NAME_LENGTH = 100;` menjadi `#define MAX_HEADER_NAME_LENGTH 100`
  - [x] `c_src/utils.h` & `c_src/utils.c`: ubah `extern int MAX_G_TYPE_NAME_LENGTH;` / `int MAX_G_TYPE_NAME_LENGTH = 1024;` menjadi `#define MAX_G_TYPE_NAME_LENGTH 1024`
- [x] Cek dan tangani potensi error/warning MSVC lainnya saat kompilasi dengan `/std:c11`:
  - [x] Verifikasi macro variadik (`vix_log`, `error`, `debug` di `c_src/utils.h`) dengan `/std:c11` — **OK tanpa error**
  - [x] Verifikasi `INFINITY` di `c_src/g_object/g_param_spec.c` — **OK tanpa error**
  - [x] Perbaiki `C2099` (`guint VIX_LOG_LEVEL = VIX_LOG_LEVEL_NONE;`) di `c_src/utils.c` dengan mengubah `VIX_LOG_LEVEL_*` menjadi `#define` di `c_src/utils.h`
  - [x] Perbaiki warning narrowing `C4244`: `(int)pct` di `c_src/utils.c:notify_consumed_timeslice`, serta `enif_make_int64`/`enif_make_uint64` di `c_src/g_object/g_value.c` (`get_int64`/`get_uint64`)
  - [x] Seluruh 15 file `.c` di `c_src/` lolos kompilasi `cl.exe /W3 /WX /std:c11` + link test DLL (`cl.exe /LD`) dengan 0 error & 0 warning
- [ ] Pastikan perubahan `c_src/` tetap lolos kompilasi ketat (`-Wall -Werror -Wextra -Wmissing-prototypes -std=c11`) di Linux/macOS (CI)

---

### Phase 2 — Precompiled Libvips Downloader (`build_scripts/precompiler.exs`)
> **Reasoning:** `build_scripts/precompiler.exs` sudah mendeteksi target Windows via `current_target({:win32, _})`, namun belum memetakannya ke nama aset `sharp-libvips-win32-*.tar.gz`.

- [x] Tambahkan clause Windows di `Vix.LibvipsPrecompiled.cast_target/1`:
  - [x] `{"x86_64", "windows", _}` → `{:ok, "win32-x64"}`
  - [x] `{"aarch64", "windows", _}` → `{:ok, "win32-arm64v8"}`
  - [x] `{"x86", "windows", _}` → `{:ok, "win32-ia32"}`
- [x] Tangani edge case cleanup direktori `precompiled_libvips` di Windows (`File.rm_rf!/1` menggantikan `File.rmdir/1`)
- [x] Uji eksekusi mandiri: `elixir build_scripts/precompiler.exs priv` dan pastikan `priv/precompiled_libvips/include`, `priv/precompiled_libvips/lib/libvips.lib`, dan `priv/precompiled_libvips/lib/libvips-42.dll` terunduh & terekstrak sempurna
- [ ] (Opsional/Good practice) Pertimbangkan verifikasi checksum `.integrity` jika relevan, tanpa merusak perilaku existing

---

### Phase 3 — Build System Windows (`Makefile.win`, `c_src/Makefile.win`, `mix.exs`)
> **Reasoning:** `elixir_make` di Windows memanggil `nmake /F Makefile.win`. Kita perlu menjaga paritas fitur dengan `Makefile` / `c_src/Makefile` Unix: mendukung `all`, `clean`, `clean_precompiled_libvips`, `VIX_COMPILATION_MODE`, dan output ke `$(MIX_APP_PATH)\priv\vix.dll`.

- [x] Buat root `Makefile.win` (wrapper yang memanggil `nmake` di `c_src\Makefile.win` saat `ERTS_INCLUDE_DIR` terdefinisi, mirroring `Makefile` Unix)
- [x] Buat `c_src/Makefile.win` untuk MSVC (`cl.exe` + `/LD`):
  - [x] Validasi environment (`ERTS_INCLUDE_DIR`, `ERL_INTERFACE_INCLUDE_DIR`, `ERL_INTERFACE_LIB_DIR`)
  - [x] Validasi `VIX_COMPILATION_MODE` (`PRECOMPILED_NIF_AND_LIBVIPS`, `PRECOMPILED_LIBVIPS`, `PLATFORM_PROVIDED_LIBVIPS`)
  - [x] Konfigurasi flags MSVC: `/nologo /O2 /MD /W3 /std:c11 /D_CRT_SECURE_NO_WARNINGS`, include paths ERTS + `precompiled_libvips\include` + `precompiled_libvips\include\glib-2.0` + `precompiled_libvips\lib\glib-2.0\include`
  - [x] Daftar seluruh 15 source `.c` (`c_src\*.c` dan `c_src\g_object\*.c`) dan rule kompilasi `.c.obj` / `{g_object}.c{g_object}.obj`
  - [x] Link `vix.dll` terhadap `precompiled_libvips\lib\libvips.lib` dan output ke `$(MIX_APP_PATH)\priv\vix.dll` (dengan `/IMPLIB:"vix.lib"` di `c_src\` agar `priv\` bersih)
  - [x] Implementasi target `$(PRECOMPILED_LIBVIPS_PREREQUISITE)` (`include\vips\vips.h`) yang memanggil `elixir ..\build_scripts\precompiler.exs "$(PREFIX)"`
  - [x] Implementasi dukungan `PLATFORM_PROVIDED_LIBVIPS` di Windows via `VIX_LIBVIPS_PREFIX`
  - [x] Implementasi target `clean` dan `clean_precompiled_libvips`
- [x] Perbarui `mix.exs`:
  - [x] Konfigurasikan `{:win32, :nt}` di `cc_precompiler: [compilers: ...]` (`"x86_64-windows-msvc" => {"cl", "cl"}`)
  - [x] Tambahkan `Makefile.win` dan `c_src/Makefile.win` ke `package/0` → `files:`
  - [x] `vix.lib` & `vix.exp` diarahkan ke `c_src\` sehingga `priv\vix.*` hanya mengemas `vix.dll`
  - [x] Perbarui alias `deep_clean` agar OS-aware (`nmake /NOLOGO /F Makefile.win clean_precompiled_libvips` di Windows)

---

### Phase 4 — Runtime DLL Loading & Integrasi NIF (`c_src/vix.c`, `c_src/Makefile.win`)
> **Reasoning:** Tanpa mekanisme pencarian DLL saat runtime, `:erlang.load_nif/2` di Windows gagal dengan error `126 (The specified module could not be found)` karena `LoadLibraryW` di BEAM tidak mencari di `priv/precompiled_libvips/lib/` dan tidak membaca mutasi `os:putenv("PATH")` setelah proses dimulai.

- [x] Implementasikan `/DELAYLOAD:libvips-42.dll` + `delayimp.lib` di `c_src/Makefile.win` dan pre-load `libvips-42.dll` via `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)` di `on_load` (`c_src/vix.c`):
  - [x] Resolusi otomatis relatif terhadap lokasi `vix.dll` (`<priv_dir>\precompiled_libvips\lib\libvips-42.dll`) menggunakan `GetModuleHandleExW` + `GetModuleFileNameW`
  - [x] Fallback ke `VIX_LIBVIPS_PREFIX\bin\libvips-42.dll` & `VIX_LIBVIPS_PREFIX\lib\libvips-42.dll` untuk mode `PLATFORM_PROVIDED_LIBVIPS`
- [x] Uji loading NIF: `VIX_COMPILATION_MODE=PRECOMPILED_LIBVIPS mix run -e "IO.inspect(Vix.Vips.version())"` → `"8.18.7"`
- [x] Verifikasi clean shutdown (`on_unload` → `vix_async_stop` + `vix_cleanup_stop`) keluar bersih dengan exit code 0

---

### Phase 5 — Verifikasi Test Suite & Edge Cases Windows
> **Reasoning:** Windows memiliki perbedaan perilaku penting dibanding POSIX: file locking (file yang masih dibuka tidak bisa dihapus/overwrite), path separator (`\` vs `/`), encoding UTF-8 path, dan timing thread/GC.

- [x] Jalankan seluruh test suite: `VIX_COMPILATION_MODE=PRECOMPILED_LIBVIPS mix test --trace` — **290 passed (151 doctests, 139 tests), 0 failures (1.7s)**
- [x] Audit dan perbaiki kegagalan test jika ada:
  - [x] `test/vix/vips/image_test.exs` — **Lulus 100%**
  - [x] `test/vix/nif_test.exs` — **Lulus 100%**
  - [x] `test/vix/resource_cleanup_test.exs` — **Lulus 100%**
  - [x] `test/vix/foreign_test.exs` & `test/vix/vips_block_test.exs` — **Lulus 100%**
- [x] Uji coba kompilasi ulang incremental (`mix compile` ulang tanpa clean, `mix clean`, `mix deep_clean`) — **Lulus (fix `$(VIX)` depend ke `$(PRECOMPILED_LIBVIPS_PREREQUISITE)` = `libvips.lib` di `c_src/Makefile.win`)**
- [ ] Uji coba sebagai dependency di proyek Elixir terpisah (simulasi user memakai `{:vix, path: "..."}`) termasuk test `mix release` untuk memastikan DLL ikut terbundel dan ter-load dengan benar
- [x] Uji precompile lokal: `mix precompile` (`deep_clean` + `elixir_make.precompile`) berhasil menghasilkan `vix-nif-2.18-x86_64-windows-msvc-0.44.0.tar.gz` berisi `vix.dll`, `precompiled_libvips/lib/libvips-42.dll`, dan `precompiled_libvips/lib/libvips.lib` *(catatan: `mix elixir_make.checksum --only-local` mencari NIF `2.16`/`2.17` di GitHub release yang belum ada sebelum rilis)*

---

### Phase 6 — CI, Precompile Release Pipeline, dan Dokumentasi
> **Reasoning:** Agar dukungan Windows dapat diterima upstream (`akash-akya/vix`) dan tidak regress meskipun maintainer tidak punya mesin Windows, seluruh build + test + precompile harus otomatis di GitHub Actions.

- [x] Update `.github/workflows/ci.yaml`:
  - [x] Tambah job `windows-precompiled-libvips` pada `windows-latest` (`erlef/setup-beam@v1` + `ilammy/msvc-dev-cmd@v1`, `VIX_COMPILATION_MODE=PRECOMPILED_LIBVIPS`, `mix test --trace` + `mix precompile`)
- [x] Update `.github/workflows/precompile.yaml`:
  - [x] Tambah job `windows` pada `windows-latest` dengan matrix OTP `25.x` (NIF `2.16`) dan `27.x` (NIF `2.17`), `ilammy/msvc-dev-cmd@v1`, `mix elixir_make.precompile`, dan upload `cache/*.tar.gz` ke GitHub Release
- [x] Update dokumentasi:
  - [x] `README.md` (catatan dukungan Windows, precompiled binary, dan syarat Visual Studio Build Tools jika build dari source)
  - [x] `DEVELOPMENT.md` (tabel target mapping Windows, perintah build/test Windows, catatan `libvips-42.dll` + `/DELAYLOAD` vs `libvips-cpp`)
- [x] Quality gates lokal Windows hijau: `mix credo --strict`, `mix compile --warnings-as-errors`, `mix test --trace` (290/290 passed)

---

## 4. Risiko & Mitigasi

| Risiko | Dampak | Mitigasi |
| --- | --- | --- |
| **Versi OTP lokal (OTP 29) vs NIF versions di `mix.exs` (`2.16`, `2.17`)** | Precompiler bisa menghasilkan atau mencari versi NIF berbeda jika OTP 29 menaikkan NIF version | Cek `:erlang.system_info(:nif_version)` di awal Phase 0; uji juga di CI dengan OTP 25, 27, 28 |
| **`vips-dev-x64-web` punya subset format berbeda dibanding full Linux build** | Beberapa test di `foreign_test.exs` atau `operation_test.exs` mungkin mengasumsikan loader/format tertentu (mis. PDF/FITS/Matio) | Bandingkan hasil test di Phase 5; `sharp-libvips` Linux juga memakai subset `web` yang sama, jadi ekspektasi `PRECOMPILED_LIBVIPS` seharusnya sudah seragam |
| **`vix.*` di `make_precompiler_priv_paths` ikut mengemas `vix.lib` & `vix.exp`** | File tidak perlu ikut masuk tarball release Windows | Hapus `vix.lib`/`vix.exp` setelah link di `c_src/Makefile.win` atau arahkan `/IMPLIB:` ke folder build temporary |
| **Windows File Locking pada test temp files** | `File.rm` / `Briefly` gagal menghapus file gambar jika `VipsImage` masih memegang handle belum ter-GC/unref oleh cleanup thread | Pastikan urutan unref / `System.tmp_dir!` aman di Phase 5; periksa apakah ada test yang menghapus file sambil image masih hidup |
| **`cc_precompiler` `0.1.11` vs `0.2.x` perilaku target Windows** | Konfigurasi `compilers` atau deteksi target di Windows bisa berbeda antar minor version | Cek implementasi `deps/cc_precompiler` langsung setelah `mix deps.get` di Phase 0 sebelum mengunci konfigurasi `mix.exs` |

---

## 5. Log Progres

- **2026-11-28:** Audit awal codebase `vix` (`v0.44.0`), issue #79, dan fork `akash-akya/sharp-libvips` (`v8.18.7-rc2`). Terkonfirmasi: asset `win32-{x64,arm64v8,ia32}` tersedia, 0 missing exported symbols pada `libvips-42.dll`/`libvips.lib`, dan kode POSIX `pipe.c` sudah diganti GLib. Dokumen `track.md` dibuat.
- **2026-11-28 (Phase 0 Selesai):** Validasi lingkungan & baseline lulus semua: Elixir `1.20.2`, OTP `29` (NIF `2.18`), MSVC `cl.exe 19.44.35225` & `nmake.exe` tersedia di PATH, `mix deps.get` bersih (`cc_precompiler 0.1.11` terkonfirmasi memakai `"x86_64-windows-msvc" => {"cl", "cl"}`), ekstraksi `sharp-libvips-win32-x64.tar.gz` via `:erl_tar.extract/2` dan kompilasi uji `#include <vips/vips.h>` dengan `cl.exe /std:c11` berhasil tanpa error.
- **2026-11-28 (Phase 1 Selesai - Verifikasi Lokal Windows):** Seluruh `ssize_t` → `size_t` dan VLA → `#define` selesai; `VIX_LOG_LEVEL_*` diubah ke `#define` (`C2099`), serta warning `C4244` di `utils.c` dan `g_value.c` diperbaiki. Seluruh 15 file C di `c_src/` lolos kompilasi MSVC `/W3 /WX /std:c11` dan test-link `vix_test.dll` dengan 0 error & 0 warning. (Verifikasi Linux/macOS CI menyusul di Phase 6).
- **2026-11-28 (Phase 2 Selesai):** Menambahkan target Windows (`win32-x64`, `win32-arm64v8`, `win32-ia32`) di `build_scripts/precompiler.exs`, mengganti `File.rmdir/1` dengan `File.rm_rf!/1`, dan memverifikasi `elixir build_scripts/precompiler.exs priv` mengunduh serta mengekstrak `include`, `libvips-42.dll`, dan `libvips.lib` dengan sukses.
- **2026-11-28 (Phase 3 Selesai):** Membuat `Makefile.win` dan `c_src/Makefile.win`, serta memperbarui `mix.exs` (`cc_precompiler`, `package.files`, `deep_clean`). `VIX_COMPILATION_MODE=PRECOMPILED_LIBVIPS mix compile` berhasil membangun `_build/dev/lib/vix/priv/vix.dll` via `nmake` & `cl.exe` tanpa warning/error (gagalnya `@on_load` di `Vix.Nif` memang diharapkan sebelum Phase 4).
- **2026-11-28 (Phase 4 Selesai):** Pengujian menunjukkan `os:putenv("PATH", ...)` maupun menaruh `libvips-42.dll` sejajar `vix.dll` tidak dibaca oleh `LoadLibraryW` BEAM. Solusi `/DELAYLOAD:libvips-42.dll` + `delayimp.lib` di `c_src/Makefile.win` dan `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)` di `on_load` (`c_src/vix.c`) berhasil link tanpa `LNK1194`, mengompilasi 27 file Elixir `vix`, dan mengembalikan `Vix.Vips.version() == "8.18.7"` dengan clean shutdown (exit code 0).
- **2026-11-28 (Phase 5 Selesai):** Seluruh test suite lulus (**290 passed: 151 doctests, 139 tests, 0 failures**), `mix compile --warnings-as-errors` dan `mix credo --strict` lulus. Memperbaiki dependency `$(VIX)` di `c_src/Makefile.win` ke `$(PRECOMPILED_LIBVIPS_PATH)\lib\libvips.lib` sehingga `mix precompile` (`deep_clean` + `elixir_make.precompile`) berhasil menghasilkan arsip `vix-nif-2.18-x86_64-windows-msvc-0.44.0.tar.gz` yang bersih (`vix.dll`, `libvips-42.dll`, `libvips.lib`).
- **2026-11-28 (Phase 6 Selesai):** Menambahkan job `windows-precompiled-libvips` di `.github/workflows/ci.yaml`, job `windows` di `.github/workflows/precompile.yaml`, serta memperbarui dokumentasi di `README.md` dan `DEVELOPMENT.md`. Siap untuk verifikasi CI multi-OS (Linux/macOS/Windows) saat push ke GitHub.
