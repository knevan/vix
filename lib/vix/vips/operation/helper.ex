defmodule Vix.Vips.Operation.Helper do
  @moduledoc false

  alias Vix.GObject.GParamSpec
  alias Vix.Nif
  alias Vix.Type
  alias Vix.Vips.Operation.Error

  def input_to_nif_terms(args, in_pspec) do
    args
    |> Enum.reduce([], fn {name, value}, terms ->
      # skip unsupported additional arguments
      case Map.fetch(in_pspec, name) do
        :error ->
          terms

        {:ok, pspec} ->
          term = Type.to_nif_term(pspec.type, value, pspec.data)
          [{name, term} | terms]
      end
    end)
  end

  def vips_enum_list do
    Nif.nif_vips_enum_list()
  end

  def vips_flag_list do
    Nif.nif_vips_flag_list()
  end

  def vips_immutable_operation_list do
    vips_operation_list()
    |> Enum.reject(&mutable_operation?/1)
  end

  def vips_mutable_operation_list do
    vips_operation_list()
    |> Enum.filter(&mutable_operation?/1)
  end

  def vips_operation_list do
    vips_operation_list_with_flags()
    |> Enum.map(fn {name, _flags} -> name end)
    |> Enum.uniq()
    |> Enum.reject(&unsupported_operation?/1)
  end

  defp vips_operation_list_with_flags do
    key = {__MODULE__, :op_list_with_flags}

    case :persistent_term.get(key, nil) do
      nil ->
        list = Nif.nif_vips_operation_list()
        :persistent_term.put(key, list)
        list

      list ->
        list
    end
  end

  defp vips_operation_flags_map do
    key = {__MODULE__, :op_flags_map}

    case :persistent_term.get(key, nil) do
      nil ->
        map = Map.new(vips_operation_list_with_flags())
        :persistent_term.put(key, map)
        map

      map ->
        map
    end
  end

  def output_to_erl_terms(nif_out_args, required_out_pspec, optional_out_pspec) do
    {required, optional} =
      Enum.reduce(nif_out_args, {[], []}, fn arg, acc ->
        collect_output_arg(arg, required_out_pspec, optional_out_pspec, acc)
      end)

    required = sort_required_outputs(required)

    case {required, optional} do
      {[], []} ->
        :ok

      # if it is single value then unwrap and return as single term
      {[term], []} ->
        {:ok, term}

      {required, []} ->
        {:ok, List.to_tuple(required)}

      {required, optional} ->
        {:ok, List.to_tuple(required ++ [Map.new(optional)])}
    end
  end

  defp collect_output_arg({param, value}, required_out_pspec, optional_out_pspec, {req, opt}) do
    case Map.fetch(required_out_pspec, param) do
      {:ok, pspec} ->
        {[{pspec.priority, Type.to_erl_term(pspec.type, value)} | req], opt}

      :error ->
        collect_optional_output_arg(param, value, optional_out_pspec, req, opt)
    end
  end

  defp collect_optional_output_arg(param, value, optional_out_pspec, req, opt) do
    case Map.fetch(optional_out_pspec, param) do
      {:ok, pspec} ->
        {req, [{String.to_atom(param), Type.to_erl_term(pspec.type, value)} | opt]}

      :error ->
        raise Error, message: "Invalid operation output field: #{param}"
    end
  end

  defp sort_required_outputs([]), do: []
  defp sort_required_outputs([{_, value}]), do: [value]

  defp sort_required_outputs(list) do
    list
    |> Enum.sort_by(fn {priority, _} -> priority end)
    |> Enum.map(fn {_, value} -> value end)
  end

  def prepare_doc(name, desc, required_in, optional_in, required_out, optional_out) do
    """
    #{String.capitalize(to_string(desc))}#{untrusted_doc(name)}

    ## Arguments
    #{required_in_doc(required_in)}

    #{optional_in_doc(optional_in)}

    #{output_values_doc(required_out, optional_out)}
    """
  end

  @untrusted_doc """
  > #### Untrusted {: .warning}
  >
  > Not tested against malicious input. Avoid it for untrusted images,
  > or block it with `Vix.Vips.block_untrusted_set/1`.
  """

  defp untrusted_doc(name) do
    flags = Map.get(vips_operation_flags_map(), name, [])

    if :untrusted in flags do
      "\n\n" <> String.trim_trailing(@untrusted_doc)
    else
      ""
    end
  end

  def operation_args_spec(name) do
    key = {__MODULE__, :op_spec, name}

    case :persistent_term.get(key, nil) do
      nil ->
        spec = build_operation_args_spec(name)
        :persistent_term.put(key, spec)
        spec

      spec ->
        spec
    end
  end

  defp build_operation_args_spec(name) do
    {desc, args} = vips_operation_arguments(name)

    args =
      Enum.reject(args, fn %{flags: flags} ->
        # skip required deprecated arguments, but allow optional deprecated arguments.
        # This is similar to ruby-vips.
        :vips_argument_deprecated in flags
      end)

    {input, rest} =
      Enum.split_with(args, fn %{flags: flags} ->
        :vips_argument_input in flags
      end)

    {output, _rest} =
      Enum.split_with(rest, fn %{flags: flags} ->
        :vips_argument_output in flags
      end)

    {required_input, optional_input} =
      Enum.split_with(input, fn %{flags: flags} ->
        :vips_argument_required in flags
      end)

    {required_output, optional_output} =
      Enum.split_with(output, fn %{flags: flags} ->
        :vips_argument_required in flags
      end)

    optional_input =
      Enum.filter(optional_input, fn pspec ->
        Type.supported?(pspec.type)
      end)

    required_input = Enum.sort_by(required_input, & &1.priority)
    required_output = Enum.sort_by(required_output, & &1.priority)

    io_bound =
      Enum.any?(required_input ++ optional_input, fn %{param_name: param_name} ->
        param_name in ["filename", "input-profile", "output-profile", "profile"]
      end)

    %{
      desc: desc,
      io_bound: io_bound,
      in_req_spec: required_input,
      in_opt_spec: optional_input,
      out_req_spec: required_output,
      out_opt_spec: optional_output,
      in_spec_map: Map.new(required_input ++ optional_input, &{&1.param_name, &1}),
      in_req_resolved: Enum.map(required_input, &{&1.param_name, Type.module(&1.type), &1.data}),
      in_opt_atom_map:
        Map.new(optional_input, fn pspec ->
          {String.to_atom(pspec.param_name),
           {pspec.param_name, Type.module(pspec.type), pspec.data}}
        end),
      out_req_map: Map.new(required_output, &{&1.param_name, &1}),
      out_opt_map: Map.new(optional_output, &{&1.param_name, &1}),
      out_req_resolved:
        Map.new(required_output, &{&1.param_name, {&1.priority, Type.module(&1.type)}}),
      out_opt_resolved:
        Map.new(optional_output, fn pspec ->
          {pspec.param_name, {String.to_atom(pspec.param_name), Type.module(pspec.type)}}
        end)
    }
  end

  def function_name(name), do: to_string(name) |> String.downcase() |> String.to_atom()

  def normalize_input_variable_names(specs) do
    Enum.map(specs, fn
      %{param_name: "in"} = param ->
        %{param | param_name: "input"}

      param ->
        param
    end)
  end

  def atom_typespec_ast(list) do
    Enum.reduce(list, &{:|, [], [&1, &2]})
  end

  def type_name(name) do
    to_string(name)
    |> Macro.underscore()
    |> String.to_atom()
    |> Macro.var(__MODULE__)
  end

  def output_typespec(required, optional) do
    case {required, optional} do
      {[], []} ->
        quote do
          :ok | {:error, term()}
        end

      {[pspec], []} ->
        quote do
          {:ok, unquote(typespec(pspec))} | {:error, term()}
        end

      {pspec_list, []} ->
        quote do
          {:ok, {unquote_splicing(required_args_typespec(pspec_list))}}
          | {:error, term()}
        end

      {pspec_list, optional} ->
        optional_out = optional_args_typespec(optional)

        quote do
          {:ok,
           {unquote_splicing(required_args_typespec(pspec_list)),
            %{unquote_splicing(optional_out)}}}
          | {:error, term()}
        end
    end
  end

  def bang_output_typespec(required, optional) do
    case {required, optional} do
      {[], []} ->
        quote do
          :ok | no_return()
        end

      {[pspec], []} ->
        quote do
          unquote(typespec(pspec)) | no_return()
        end

      {pspec_list, []} ->
        quote do
          {unquote_splicing(required_args_typespec(pspec_list))}
          | no_return()
        end

      {pspec_list, optional} ->
        optional_out = optional_args_typespec(optional)

        quote do
          {unquote_splicing(required_args_typespec(pspec_list)),
           %{unquote_splicing(optional_out)}}
          | no_return()
        end
    end
  end

  def func_typespec(func_name, required_in, optional_in, required_out, optional_out) do
    quote do
      unquote(func_name)(
        unquote_splicing(
          if optional_in == [] do
            required_args_typespec(required_in)
          else
            required_args_typespec(required_in) ++ [optional_args_typespec(optional_in)]
          end
        )
      ) ::
        unquote(output_typespec(required_out, optional_out))
    end
  end

  def bang_func_typespec(func_name, required_in, optional_in, required_out, optional_out) do
    quote do
      unquote(func_name)(
        unquote_splicing(
          if optional_in == [] do
            required_args_typespec(required_in)
          else
            required_args_typespec(required_in) ++ [optional_args_typespec(optional_in)]
          end
        )
      ) ::
        unquote(bang_output_typespec(required_out, optional_out))
    end
  end

  def operation_call(name, args, opts) do
    operation_call(name, args, opts, operation_args_spec(name))
  end

  def operation_call(
        name,
        args,
        opts,
        %{in_req_resolved: in_req, in_opt_atom_map: opt_map} = spec
      ) do
    case build_operation_nif_args(args, opts, in_req, opt_map) do
      {:error, _} = error ->
        error

      nif_args ->
        nif_operation_call(name, nif_args, spec)
    end
  end

  def operation_call(name, args, opts, %{desc: _} = spec) do
    nif_args = cast_arguments_to_nif_terms(args, opts, spec.in_req_spec, spec.in_opt_spec)
    nif_operation_call(name, nif_args, spec)
  end

  # Runs the operation on a thread, which sends `{ref, result}` to the caller.
  # For calls that wait on an Elixir process, such as a streaming save.
  def async_operation_call(ref, name, args, opts) do
    spec = operation_args_spec(name)
    nif_args = build_operation_nif_args(args, opts, spec.in_req_resolved, spec.in_opt_atom_map)
    Vix.Nif.nif_vips_operation_call_async(ref, name, nif_args)
  end

  def operation_error({label, error}), do: String.trim("#{label}: #{error}")
  def operation_error(reason), do: reason

  def mutable_operation_call(name, image, arg_terms, %{in_req_spec: [image_spec | _]} = spec) do
    image_term = Type.to_nif_term(image_spec.type, image, image_spec.data)
    nif_args = [{image_spec.param_name, image_term} | arg_terms]
    nif_operation_call(name, nif_args, spec)
  end

  @array_modules [
    Vix.Vips.Array.Double,
    Vix.Vips.Array.Int,
    Vix.Vips.Array.Image,
    Vix.Vips.Array.Enum.VipsBlendMode
  ]

  def to_operation_nif_term(mod, value, data) when mod in @array_modules do
    if Vix.Nif.nif_abi_version() >= 1 do
      mod.to_nif_list(value, data)
    else
      mod.to_nif_term(value, data)
    end
  end

  def to_operation_nif_term(mod, value, data) do
    mod.to_nif_term(value, data)
  end

  def optional_to_nif_terms([], _opt_map, acc), do: acc

  def optional_to_nif_terms([{name, value} | rest], opt_map, acc) do
    acc =
      case Map.fetch(opt_map, name) do
        {:ok, {str_name, mod, data}} ->
          [{str_name, to_operation_nif_term(mod, value, data)} | acc]

        :error ->
          acc
      end

    optional_to_nif_terms(rest, opt_map, acc)
  end

  def fast_output_to_erl_terms(nif_out_args, req_map, opt_map) do
    {required, optional} =
      Enum.reduce(nif_out_args, {[], []}, fn arg, acc ->
        collect_fast_output_arg(arg, req_map, opt_map, acc)
      end)

    format_output_result(sort_required_outputs(required), optional)
  end

  def required_input_terms_ast(in_req_spec, req_params) do
    direct_array_list? = Vix.Nif.nif_abi_version() >= 1

    in_req_spec
    |> Enum.zip(req_params)
    |> Enum.reduce([], fn {pspec, var}, acc ->
      mod = Type.module(pspec.type)
      data = Macro.escape(pspec.data)

      term_ast =
        if direct_array_list? and mod in @array_modules do
          quote do
            unquote(mod).to_nif_list(unquote(var), unquote(data))
          end
        else
          quote do
            unquote(mod).to_nif_term(unquote(var), unquote(data))
          end
        end

      [{pspec.param_name, term_ast} | acc]
    end)
  end

  def nif_call_ast(name, nif_args_var, %{out_req_spec: [], out_opt_spec: []} = spec) do
    nif_fun = operation_nif_fun(spec)

    quote do
      case Vix.Nif.unquote(nif_fun)(unquote(name), unquote(nif_args_var)) do
        {:ok, []} ->
          :ok

        {:ok, nif_out_args} ->
          Vix.Vips.Operation.Helper.fast_output_to_erl_terms(nif_out_args, %{}, %{})

        {:error, reason} ->
          {:error, Vix.Vips.Operation.Helper.operation_error(reason)}
      end
    end
  end

  def nif_call_ast(name, nif_args_var, %{out_req_spec: [single], out_opt_spec: []} = spec) do
    nif_fun = operation_nif_fun(spec)
    out_mod = Type.module(single.type)

    out_expr =
      if out_mod == :unsupported do
        quote(do: out_val)
      else
        quote(do: unquote(out_mod).to_erl_term(out_val))
      end

    quote do
      case Vix.Nif.unquote(nif_fun)(unquote(name), unquote(nif_args_var)) do
        {:ok, [{unquote(single.param_name), out_val}]} ->
          {:ok, unquote(out_expr)}

        {:ok, nif_out_args} ->
          Vix.Vips.Operation.Helper.fast_output_to_erl_terms(
            nif_out_args,
            unquote(Macro.escape(spec.out_req_resolved)),
            %{}
          )

        {:error, reason} ->
          {:error, Vix.Vips.Operation.Helper.operation_error(reason)}
      end
    end
  end

  def nif_call_ast(name, nif_args_var, spec) do
    nif_fun = operation_nif_fun(spec)

    quote do
      case Vix.Nif.unquote(nif_fun)(unquote(name), unquote(nif_args_var)) do
        {:ok, nif_out_args} ->
          Vix.Vips.Operation.Helper.fast_output_to_erl_terms(
            nif_out_args,
            unquote(Macro.escape(spec.out_req_resolved)),
            unquote(Macro.escape(spec.out_opt_resolved))
          )

        {:error, reason} ->
          {:error, Vix.Vips.Operation.Helper.operation_error(reason)}
      end
    end
  end

  defp operation_nif_fun(%{io_bound: false}), do: :nif_vips_operation_call_cpu
  defp operation_nif_fun(_spec), do: :nif_vips_operation_call

  defp build_operation_nif_args(args, opts, in_req, opt_map) do
    if length(args) != length(in_req) do
      {:error, "Expected #{length(in_req)} required arguments, got #{length(args)}"}
    else
      req_terms = required_to_nif_terms(in_req, args, [])
      optional_to_nif_terms(opts, opt_map, req_terms)
    end
  end

  defp required_to_nif_terms([], [], acc), do: acc

  defp required_to_nif_terms([{str_name, mod, data} | rest_spec], [val | rest_args], acc) do
    required_to_nif_terms(
      rest_spec,
      rest_args,
      [{str_name, to_operation_nif_term(mod, val, data)} | acc]
    )
  end

  defp collect_fast_output_arg({param, value}, req_map, opt_map, {req, opt}) do
    case Map.fetch(req_map, param) do
      {:ok, {priority, mod}} ->
        {[{priority, convert_erl_term(mod, value)} | req], opt}

      :error ->
        collect_fast_optional_output_arg(param, value, opt_map, req, opt)
    end
  end

  defp collect_fast_optional_output_arg(param, value, opt_map, req, opt) do
    case Map.fetch(opt_map, param) do
      {:ok, {atom_key, mod}} ->
        {req, [{atom_key, convert_erl_term(mod, value)} | opt]}

      :error ->
        raise Error, message: "Invalid operation output field: #{param}"
    end
  end

  defp convert_erl_term(:unsupported, value), do: value
  defp convert_erl_term(mod, value), do: mod.to_erl_term(value)

  defp format_output_result([], []), do: :ok
  defp format_output_result([term], []), do: {:ok, term}
  defp format_output_result(required, []), do: {:ok, List.to_tuple(required)}

  defp format_output_result(required, optional) do
    {:ok, List.to_tuple(required ++ [Map.new(optional)])}
  end

  defp nif_operation_call(
         name,
         nif_args,
         %{out_req_resolved: req_map, out_opt_resolved: opt_map} = spec
       ) do
    res =
      if Map.get(spec, :io_bound, true) do
        Vix.Nif.nif_vips_operation_call(name, nif_args)
      else
        Vix.Nif.nif_vips_operation_call_cpu(name, nif_args)
      end

    case res do
      {:ok, nif_out_args} ->
        fast_output_to_erl_terms(nif_out_args, req_map, opt_map)

      {:error, reason} ->
        {:error, operation_error(reason)}
    end
  end

  defp nif_operation_call(name, nif_args, spec) do
    case Vix.Nif.nif_vips_operation_call(name, nif_args) do
      {:ok, nif_out_args} ->
        output_to_erl_terms(
          nif_out_args,
          Map.new(spec.out_req_spec, &{&1.param_name, &1}),
          Map.new(spec.out_opt_spec, &{&1.param_name, &1})
        )

      {:error, reason} ->
        {:error, operation_error(reason)}
    end
  end

  def cast_arguments_to_nif_terms(args, opts, args_spec, opts_spec) do
    all_args_spec = Map.new(args_spec ++ opts_spec, &{&1.param_name, &1})
    cast_arguments_to_nif_terms(args, opts, args_spec, opts_spec, all_args_spec)
  end

  def cast_arguments_to_nif_terms(args, _opts, args_spec, _opts_spec, _all_args_spec)
      when length(args) != length(args_spec) do
    {:error, "Expected #{length(args_spec)} required arguments, got #{length(args)}"}
  end

  def cast_arguments_to_nif_terms(args, [], args_spec, _opts_spec, all_args_spec) do
    args_values =
      Enum.zip_with(args_spec, args, fn %{param_name: param_name}, value ->
        {param_name, value}
      end)

    input_to_nif_terms(args_values, all_args_spec)
  end

  def cast_arguments_to_nif_terms(args, opts, args_spec, _opts_spec, all_args_spec) do
    args_values =
      Enum.zip_with(args_spec, args, fn %{param_name: param_name}, value ->
        {param_name, value}
      end)

    opt_values =
      Enum.map(opts, fn {name, value} ->
        {Atom.to_string(name), value}
      end)

    input_to_nif_terms(args_values ++ opt_values, all_args_spec)
  end

  defp mutable_operation?(operation_name) do
    {_desc, args} = vips_operation_arguments(operation_name)

    Enum.any?(args, fn %{type: type} ->
      type == "MutableVipsImage"
    end)
  end

  defp unsupported_operation?(operation_name) do
    {_desc, args} = vips_operation_arguments(operation_name)

    Enum.any?(args, fn %{value_type: value_type} ->
      value_type == "VipsSource" || value_type == "VipsTarget"
    end)
  end

  defp vips_operation_arguments(name) do
    key = {__MODULE__, :op_raw_args, name}

    case :persistent_term.get(key, nil) do
      nil ->
        {description, args} = Nif.nif_vips_operation_get_arguments(name)

        args =
          Enum.map(args, fn {arg_name, spec_details, priority, flags} ->
            {desc, spec_type, value_type, data} = spec_details

            GParamSpec.new(%{
              name: arg_name,
              desc: desc,
              spec_type: spec_type,
              value_type: value_type,
              data: data,
              priority: priority,
              flags: flags
            })
          end)

        result = {description, args}
        :persistent_term.put(key, result)
        result

      result ->
        result
    end
  end

  defp default(pspec) do
    type = pspec.type
    data = pspec.data

    if Type.default(type, data) == :unsupported do
      ""
    else
      "Default: `#{inspect(Type.default(type, data))}`"
    end
  end

  defp optional_in_doc([]), do: ""

  defp optional_in_doc(optional_in) do
    optional_args =
      Enum.map_join(optional_in, "\n", fn pspec ->
        "* #{pspec.param_name} - #{pspec.desc}. #{default(pspec)}"
      end)

    """
    ## Optional
    #{optional_args}
    """
  end

  defp required_in_doc(required_in) do
    Enum.map_join(required_in, "\n", fn pspec ->
      "  * #{pspec.param_name} - #{pspec.desc}"
    end)
  end

  def output_values_doc([], []), do: ""
  def output_values_doc([_], []), do: ""

  def output_values_doc(required_out, optional_out) do
    required_out_values =
      Enum.map_join(required_out, "\n", fn pspec ->
        "* #{pspec.param_name} - #{pspec.desc}. (`#{Macro.to_string(typespec(pspec))}`)"
      end)

    """
    ## Returns
    Operation returns a tuple

    #{required_out_values}

    #{optional_out_doc(optional_out)}
    """
  end

  defp optional_out_doc([]), do: ""

  defp optional_out_doc(optional_out) do
    optional_out_values =
      Enum.map_join(optional_out, "\n", fn pspec ->
        "* #{pspec.param_name} - #{pspec.desc}. (`#{Macro.to_string(typespec(pspec))}`)"
      end)

    """
    Last value of the tuple is a map of additional output values as key-value pair.
    #{optional_out_values}
    """
  end

  defp typespec(%GParamSpec{} = pspec) do
    case pspec.type do
      {:enum, name} ->
        type_name(name)

      {:flags, name} ->
        type_name(name)

      type ->
        Type.typespec(type)
    end
  end

  defp required_args_typespec(psepc_list) do
    Enum.map(psepc_list, &typespec/1)
  end

  defp optional_args_typespec(psepc_list) do
    Enum.map(psepc_list, fn pspec ->
      {String.to_atom(pspec.param_name), typespec(pspec)}
    end)
  end
end
