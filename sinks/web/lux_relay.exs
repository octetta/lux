#!/usr/bin/env elixir
# Single-file Elixir OTP relay & process supervisor for `lux` over `srr`.
#
# Serves `sinks/web/index.html` on http://localhost:4000, upgrades `/ws` to a
# binary WebSocket sink, and bridges `LUX_DIR_INPUT` / `LUX_DIR_DRAW` packets
# over UDP to the `sid_console` C process (supervising it via an Erlang Port).
#
# Usage:
#   elixir sinks/web/lux_relay.exs

defmodule Srr.Wire do
  @moduledoc "Elixir binary codec for SRR UDP datagrams ([32B LE Header][Payload][2B LE CRC-16-CCITT])."
  import Bitwise

  @magic 0x53525231
  @version 1
  @msg_pulse 5

  @svc_ui 0x0060
  @op_input 0x0001
  @op_draw 0x0002

  def svc_ui, do: @svc_ui
  def op_input, do: @op_input
  def op_draw, do: @op_draw

  def crc16(data) when is_binary(data), do: crc16(data, 0xFFFF)
  defp crc16(<<>>, crc), do: crc

  defp crc16(<<byte, rest::binary>>, crc) do
    crc = Enum.reduce(0..7, bxor(crc, byte <<< 8), fn _, acc ->
      if (acc &&& 0x8000) != 0,
        do: bxor((acc <<< 1) &&& 0xFFFF, 0x1021),
        else: (acc <<< 1) &&& 0xFFFF
    end)

    crc16(rest, crc)
  end

  def encode_pulse(service_id, op_id, payload, session_id \\ 0) do
    hdr =
      <<@magic::32-little, @version::16-little, @msg_pulse::16-little, 0::16-little,
        service_id::16-little, op_id::16-little, 0::16-little, session_id::32-little,
        0::64-little, byte_size(payload)::32-little>>

    body = hdr <> payload
    body <> <<crc16(body)::16-little>>
  end

  def decode(
        <<@magic::32-little, @version::16-little, msg_type::16-little, _flags::16-little,
          service_id::16-little, op_id::16-little, _res::16-little, _sess::32-little,
          _trans::64-little, plen::32-little, payload::binary-size(plen),
          expected_crc::16-little>> = dgram
      ) do
    body_len = byte_size(dgram) - 2
    <<body::binary-size(^body_len), _::16>> = dgram

    if crc16(body) == expected_crc do
      {:ok, %{msg_type: msg_type, service_id: service_id, op_id: op_id, payload: payload}}
    else
      {:error, :bad_crc}
    end
  end

  def decode(_), do: {:error, :malformed}
end

if "--check" in System.argv() do
  0x29B1 = Srr.Wire.crc16("123456789")
  sample = <<0x49, 6, 0::80>>
  pkt = Srr.Wire.encode_pulse(0x0060, 0x0001, sample)
  {:ok, %{service_id: 0x0060, op_id: 0x0001, payload: ^sample}} = Srr.Wire.decode(pkt)
  bad = binary_part(pkt, 0, byte_size(pkt) - 1) <> <<0xFF>>
  {:error, :bad_crc} = Srr.Wire.decode(bad)
  {:error, :malformed} = Srr.Wire.decode(<<1, 2, 3>>)
  IO.puts("lux_relay Srr.Wire self-check OK")
  System.halt(0)
end

Mix.install([
  {:bandit, "~> 1.5"},
  {:websock_adapter, "~> 0.5"}
])

defmodule Lux.BusBridge do
  use GenServer

  def start_link(opts), do: GenServer.start_link(__MODULE__, opts, name: __MODULE__)
  def register_sink(pid), do: GenServer.cast(__MODULE__, {:register_sink, pid})
  def send_to_engine(bin), do: GenServer.cast(__MODULE__, {:send_to_engine, bin})

  @impl true
  def init(opts) do
    engine_port = Keyword.get(opts, :engine_port, 9100)
    bin_path = Keyword.get(opts, :bin_path)

    {:ok, udp} = :gen_udp.open(0, [:binary, active: true])

    port = spawn_engine(bin_path, engine_port)

    {:ok, %{udp: udp, engine_port: engine_port, bin_path: bin_path, sinks: MapSet.new(), port: port}}
  end

  defp spawn_engine(bin_path, engine_port) do
    if bin_path && File.exists?(bin_path) do
      Port.open({:spawn_executable, bin_path}, [
        :binary,
        :exit_status,
        args: [Integer.to_string(engine_port), "--parent-stdin"]
      ])
    else
      nil
    end
  end

  @impl true
  def handle_cast({:register_sink, pid}, state) do
    Process.monitor(pid)
    {:noreply, %{state | sinks: MapSet.put(state.sinks, pid)}}
  end

  def handle_cast({:send_to_engine, bin}, state) do
    dgram = Srr.Wire.encode_pulse(Srr.Wire.svc_ui(), Srr.Wire.op_input(), bin)
    :gen_udp.send(state.udp, {127, 0, 0, 1}, state.engine_port, dgram)
    {:noreply, state}
  end

  @impl true
  def handle_info({:udp, _sock, _ip, _port, packet}, state) do
    case Srr.Wire.decode(packet) do
      {:ok, %{service_id: svc, op_id: op, payload: draw_bin}}
      when svc == 0x0060 and op == 0x0002 ->
        for sink <- state.sinks do
          send(sink, {:lux_draw, draw_bin})
        end

      {:error, reason} ->
        IO.puts("[lux_relay] srr decode #{reason} (#{byte_size(packet)}B)")
    end

    {:noreply, state}
  end

  def handle_info({:DOWN, _ref, :process, pid, _reason}, state) do
    {:noreply, %{state | sinks: MapSet.delete(state.sinks, pid)}}
  end

  def handle_info({port, {:data, out}}, %{port: port} = state) do
    IO.write("[sid_console] " <> out)
    {:noreply, state}
  end

  def handle_info({port, {:exit_status, status}}, %{port: port} = state) do
    IO.puts("[sid_console] exited with status #{status}; restarting in 1s")
    Process.send_after(self(), :spawn_engine, 1000)
    {:noreply, %{state | port: nil}}
  end

  def handle_info(:spawn_engine, %{port: nil} = state) do
    {:noreply, %{state | port: spawn_engine(state.bin_path, state.engine_port)}}
  end

  def handle_info(:spawn_engine, state), do: {:noreply, state}
end

defmodule Lux.WebSocketSink do
  @behaviour WebSock

  @impl true
  def init(_opts) do
    Lux.BusBridge.register_sink(self())
    {:ok, %{}}
  end

  @impl true
  def handle_in({bin, [opcode: :binary]}, state) do
    Lux.BusBridge.send_to_engine(bin)
    {:ok, state}
  end

  @impl true
  def handle_info({:lux_draw, packet}, state) do
    {:push, {:binary, packet}, state}
  end

  @impl true
  def terminate(_reason, _state), do: :ok
end

defmodule Lux.Router do
  use Plug.Router
  plug :match
  plug :dispatch

  @html_path Path.expand("index.html", __DIR__)

  get "/" do
    conn
    |> put_resp_content_type("text/html")
    |> send_file(200, @html_path)
  end

  get "/ws" do
    WebSockAdapter.upgrade(conn, Lux.WebSocketSink, [], timeout: 60_000)
  end

  match _ do
    send_resp(conn, 404, "Not found")
  end
end

bin_path = System.get_env("LUX_ENGINE") || Path.expand("../../build/sid_console", __DIR__)

children = [
  {Lux.BusBridge, [engine_port: 9100, bin_path: bin_path]},
  {Bandit, [plug: Lux.Router, port: 4000]}
]

{:ok, _sup} = Supervisor.start_link(children, strategy: :one_for_one, name: Lux.Supervisor)

IO.puts("lux relay running (OTP Supervisor) -> open http://localhost:4000")
Process.sleep(:infinity)
