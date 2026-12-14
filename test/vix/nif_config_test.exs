defmodule Vix.NifConfigTest do
  # Not async: mutates global :vix Application env
  use ExUnit.Case, async: false

  alias Vix.Nif

  import Vix.Support.Images

  @precompiled_nif_mode (System.get_env("VIX_COMPILATION_MODE") ||
                           "PRECOMPILED_NIF_AND_LIBVIPS") == "PRECOMPILED_NIF_AND_LIBVIPS"

  @config_keys [:nif_logger_level, :cleanup_threads, :async_pool]

  setup do
    original =
      Map.new(@config_keys, fn key ->
        {key, Application.fetch_env(:vix, key)}
      end)

    Enum.each(@config_keys, &Application.delete_env(:vix, &1))

    on_exit(fn ->
      Enum.each(original, fn
        {key, {:ok, value}} -> Application.put_env(:vix, key, value)
        {key, :error} -> Application.delete_env(:vix, key)
      end)
    end)

    :ok
  end

  describe "load_config/0" do
    test "returns defaults when no configuration is set" do
      assert Nif.load_config() == %{
               nif_logger_level: :none,
               cleanup_threads: 2,
               async_max_running_jobs: 10,
               async_max_idle_threads: 10,
               async_idle_timeout_ms: 5_000
             }
    end

    test "accepts valid keyword list configuration" do
      Application.put_env(:vix, :nif_logger_level, :warning)
      Application.put_env(:vix, :cleanup_threads, 4)

      Application.put_env(:vix, :async_pool,
        max_running_jobs: 6,
        max_idle_threads: 3,
        idle_timeout_ms: 1_500
      )

      assert Nif.load_config() == %{
               nif_logger_level: :warning,
               cleanup_threads: 4,
               async_max_running_jobs: 6,
               async_max_idle_threads: 3,
               async_idle_timeout_ms: 1_500
             }
    end

    test "accepts map configuration for async_pool" do
      Application.put_env(:vix, :nif_logger_level, :error)

      Application.put_env(:vix, :async_pool, %{
        max_running_jobs: 8,
        max_idle_threads: 2,
        idle_timeout_ms: 2_000
      })

      assert Nif.load_config() == %{
               nif_logger_level: :error,
               cleanup_threads: 2,
               async_max_running_jobs: 8,
               async_max_idle_threads: 2,
               async_idle_timeout_ms: 2_000
             }
    end

    test "defaults max_idle_threads to max_running_jobs when omitted" do
      Application.put_env(:vix, :async_pool, max_running_jobs: 4)

      assert %{
               async_max_running_jobs: 4,
               async_max_idle_threads: 4,
               async_idle_timeout_ms: 5_000
             } = Nif.load_config()
    end

    test "preserves zero for max_idle_threads and idle_timeout_ms" do
      Application.put_env(:vix, :async_pool,
        max_running_jobs: 4,
        max_idle_threads: 0,
        idle_timeout_ms: 0
      )

      assert %{
               async_max_running_jobs: 4,
               async_max_idle_threads: 0,
               async_idle_timeout_ms: 0
             } = Nif.load_config()
    end

    test "clamps values exceeding upper bounds" do
      Application.put_env(:vix, :cleanup_threads, 100)

      Application.put_env(:vix, :async_pool,
        max_running_jobs: 5_000,
        max_idle_threads: 9_999,
        idle_timeout_ms: 999_999_999
      )

      assert Nif.load_config() == %{
               nif_logger_level: :none,
               cleanup_threads: 32,
               async_max_running_jobs: 1024,
               async_max_idle_threads: 1024,
               async_idle_timeout_ms: 86_400_000
             }
    end

    test "clamps max_idle_threads to resolved max_running_jobs" do
      Application.put_env(:vix, :async_pool,
        max_running_jobs: 3,
        max_idle_threads: 10
      )

      assert %{
               async_max_running_jobs: 3,
               async_max_idle_threads: 3
             } = Nif.load_config()
    end

    test "falls back to safe defaults for invalid or out-of-range values" do
      Application.put_env(:vix, :nif_logger_level, :debug)
      Application.put_env(:vix, :cleanup_threads, 0)

      Application.put_env(:vix, :async_pool,
        max_running_jobs: 0,
        max_idle_threads: -1,
        idle_timeout_ms: -50
      )

      assert Nif.load_config() == %{
               nif_logger_level: :none,
               cleanup_threads: 2,
               async_max_running_jobs: 10,
               async_max_idle_threads: 10,
               async_idle_timeout_ms: 5_000
             }

      Application.put_env(:vix, :cleanup_threads, "4")
      Application.put_env(:vix, :async_pool, [:not, :a, :keyword])

      assert Nif.load_config() == %{
               nif_logger_level: :none,
               cleanup_threads: 2,
               async_max_running_jobs: 10,
               async_max_idle_threads: 10,
               async_idle_timeout_ms: 5_000
             }
    end
  end

  describe "NIF runtime configuration" do
    if @precompiled_nif_mode do
      @tag skip: "requires NIF compiled from current source"
    end

    test "loads and streams with zero idle cache and minimal pool sizes" do
      script = """
      Application.put_env(:vix, :cleanup_threads, 1)
      Application.put_env(:vix, :async_pool,
        max_running_jobs: 2,
        max_idle_threads: 0,
        idle_timeout_ms: 0
      )

      Vix.Vips.cache_set_max(0)
      {:ok, img} = Vix.Vips.Image.new_from_file(#{inspect(img_path("puppies.jpg"))})
      {:ok, expected} = Vix.Vips.Image.write_to_buffer(img, ".jpg")

      results =
        1..6
        |> Task.async_stream(
          fn _ ->
            img
            |> Vix.Vips.Image.write_to_stream(".jpg")
            |> Enum.into(<<>>)
          end,
          max_concurrency: 6,
          timeout: 15_000
        )
        |> Enum.map(fn {:ok, bin} -> bin end)

      true = Enum.all?(results, &(&1 == expected))
      IO.write("ok")
      """

      assert {"ok", 0} = run_in_fresh_vm(script)
    end

    if @precompiled_nif_mode do
      @tag skip: "requires NIF compiled from current source"
    end

    test "applies custom idle_timeout_ms and releases worker memory after timeout" do
      script = """
      Application.put_env(:vix, :cleanup_threads, 4)
      Application.put_env(:vix, :async_pool,
        max_running_jobs: 4,
        max_idle_threads: 2,
        idle_timeout_ms: 50
      )

      Vix.Vips.cache_set_max(0)

      parent = self()

      {pid, ref} =
        spawn_monitor(fn ->
          {:ok, img} = Vix.Vips.Image.new_from_file(#{inspect(img_path("puppies.jpg"))})

          bins =
            1..8
            |> Task.async_stream(
              fn _ ->
                img
                |> Vix.Vips.Image.write_to_stream(".jpg")
                |> Enum.into(<<>>)
              end,
              max_concurrency: 8,
              timeout: 15_000
            )
            |> Enum.map(fn {:ok, bin} -> byte_size(bin) end)

          send(parent, {:sizes, bins})
        end)

      receive do
        {:sizes, bins} ->
          true = length(bins) == 8 and Enum.all?(bins, &(&1 > 0))
      after
        15_000 -> exit(:timeout)
      end

      receive do
        {:DOWN, ^ref, :process, ^pid, :normal} -> :ok
      after
        5_000 -> exit(:down_timeout)
      end

      # With idle_timeout_ms: 50, idle workers exit well before the 5s default
      # and release their per-thread libvips buffer caches.
      wait_for_zero = fn fun, attempts ->
        cond do
          Vix.Vips.tracked_get_mem() == 0 ->
            :ok

          attempts == 0 ->
            exit({:mem_not_zero, Vix.Vips.tracked_get_mem()})

          true ->
            Process.sleep(25)
            fun.(fun, attempts - 1)
        end
      end

      :ok = wait_for_zero.(wait_for_zero, 40)
      IO.write("ok")
      """

      assert {"ok", 0} = run_in_fresh_vm(script)
    end

    if @precompiled_nif_mode do
      @tag skip: "requires NIF compiled from current source"
    end

    test "concurrent small saves with zero idle cache join threads cleanly" do
      script = """
      Application.put_env(:vix, :async_pool,
        max_running_jobs: 10,
        max_idle_threads: 0,
        idle_timeout_ms: 0
      )

      image = Vix.Vips.Operation.black!(64, 64, bands: 3)

      1..16
      |> Task.async_stream(
        fn _ ->
          Enum.each(1..50, fn _ ->
            <<137, "PNG", _::binary>> =
              Vix.Vips.Image.write_to_stream(image, ".png") |> Enum.into(<<>>)
          end)
        end,
        max_concurrency: 16,
        timeout: 15_000
      )
      |> Enum.each(fn {:ok, :ok} -> :ok end)

      IO.write("ok")
      """

      assert {"ok", 0} = run_in_fresh_vm(script)
    end
  end

  defp run_in_fresh_vm(script) do
    elixir = System.find_executable("elixir") || raise "elixir executable not found"
    ebin = Application.app_dir(:vix, "ebin")

    script_path =
      Path.join(
        System.tmp_dir!(),
        "vix_nif_config_test_#{System.unique_integer([:positive])}.exs"
      )

    File.write!(script_path, script)

    try do
      System.cmd(elixir, ["-pa", ebin, script_path], stderr_to_stdout: true)
    after
      File.rm(script_path)
    end
  end
end
